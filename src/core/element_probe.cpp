#include "core/element_probe.h"

#include <objbase.h>
#include <ole2.h>
#include <oleacc.h>
#include <oleauto.h>
#include <uiautomation.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <functional>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <thread>

namespace pellic {

namespace {

constexpr int kMaxDepth = 40;
constexpr size_t kMaxWireRects = 64;
constexpr int kMaxFindAllCalls = 80;
constexpr int kMaxBranches = 3;
constexpr uint32_t kWireMagic = 0x31454C50;  // "PLE1"
// WireRequest.reserved flag: collect and send a snapshot even for an unchanged anchor
// (the tray dropped its snapshot, or the point missed it).
constexpr uint32_t kWireRequestWantSnapshot = 1;
// Whole-query budget across all descent levels. One cross-process cache build can take
// ~650 ms by itself (plain Win32 windows), so a 400 ms budget aborted the descent before
// level 2 and no smaller ancestor was ever sent. Keep it under the tray's reply timeout
// (1500 ms): the overlay keeps showing the previous chain meanwhile, so a longer budget
// only delays the new chain, never blocks hover.
constexpr auto kQueryBudget = std::chrono::milliseconds(1200);
// Snapshot collection (helper side): one bounded subtree walk inside the anchor, pruned to
// a neighbourhood of the query point, so neighbouring controls are already known locally.
constexpr int kSnapshotRadiusPx = 600;
constexpr int kSnapshotMaxDepth = 24;
constexpr auto kSnapshotBudget = std::chrono::milliseconds(250);
constexpr auto kSnapshotDeadlineSlack = std::chrono::milliseconds(150);
constexpr auto kFirstReplyTimeout = std::chrono::milliseconds(4000);
constexpr auto kReplyTimeout = std::chrono::milliseconds(1500);
constexpr auto kStopWait = std::chrono::milliseconds(60);
constexpr auto kChildExitWait = std::chrono::milliseconds(500);
constexpr wchar_t kChildGuardEnv[] = L"PELLIC_ELEMENT_PROBE_CHILD";

std::wstring g_helperExeOverride;

#pragma pack(push, 1)
struct WireRequest {
    uint32_t magic = kWireMagic;
    uint32_t reserved = 0;
    uint64_t hwnd = 0;
    int32_t x = 0;
    int32_t y = 0;
};
#pragma pack(pop)

// One reply entry: a raw rectangle plus its ElementKind (helper side maps the UIA control
// type; the tray only ever sees this coarse kind).
#pragma pack(push, 1)
struct WireElement {
    RECT rc{};
    int32_t kind = 0;
};

// Reply: header, then the chain entries, then the snapshot entries (preorder, entry 0 is
// the anchor). anchorIndex is the chain index of the anchor level, or -1 for the window.
struct WireReplyHeader {
    uint32_t chainCount = 0;
    uint32_t snapshotCount = 0;
    int32_t anchorIndex = -1;
    uint32_t reserved = 0;
};

struct WireSnapshotElement {
    RECT rc{};
    int32_t kind = 0;
    int32_t parent = -1;
};
#pragma pack(pop)

ElementKind KindFromWire(int32_t kind) noexcept {
    if (kind < static_cast<int32_t>(ElementKind::Unknown) || kind > static_cast<int32_t>(ElementKind::Display)) {
        return ElementKind::Unknown;
    }
    return static_cast<ElementKind>(kind);
}

template <typename T>
struct ComPtr {
    T* p = nullptr;
    ComPtr() = default;
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ComPtr(ComPtr&& o) noexcept : p(o.p) { o.p = nullptr; }
    ComPtr& operator=(ComPtr&& o) noexcept {
        if (this != &o) {
            reset();
            p = o.p;
            o.p = nullptr;
        }
        return *this;
    }
    ~ComPtr() { reset(); }
    void reset() {
        if (p) {
            p->Release();
            p = nullptr;
        }
    }
    T** put() {
        reset();
        return &p;
    }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

// Deep copy of a COM pointer list (each entry AddRef'ed) for keeping a candidate path alive.
template <typename T>
std::vector<ComPtr<T>> CopyComPtrs(const std::vector<ComPtr<T>>& src) {
    std::vector<ComPtr<T>> out;
    out.reserve(src.size());
    for (const ComPtr<T>& c : src) {
        ComPtr<T> copy;
        if (c) {
            copy.p = c.p;
            copy.p->AddRef();
        }
        out.push_back(std::move(copy));
    }
    return out;
}

// ---- helper process side: UI Automation ------------------------------------------------------

struct DescentState {
    IUIAutomationCacheRequest* cache = nullptr;
    IUIAutomationCondition* all = nullptr;
    POINT pt{};
    std::chrono::steady_clock::time_point deadline;
    int calls = 0;
    std::vector<ElementRect> path;
    std::vector<ElementRect> best;
    std::vector<ComPtr<IUIAutomationElement>> pathElements;
    std::vector<ComPtr<IUIAutomationElement>> bestElements;
};

ElementKind MapControlType(CONTROLTYPEID type) noexcept {
    switch (type) {
    case UIA_WindowControlTypeId: return ElementKind::Window;
    case UIA_PaneControlTypeId: return ElementKind::Pane;
    case UIA_DocumentControlTypeId: return ElementKind::Document;
    case UIA_GroupControlTypeId: return ElementKind::Group;
    case UIA_ListControlTypeId: return ElementKind::List;
    case UIA_TreeControlTypeId: return ElementKind::Tree;
    case UIA_DataGridControlTypeId: return ElementKind::DataGrid;
    case UIA_TableControlTypeId: return ElementKind::Table;
    case UIA_CustomControlTypeId: return ElementKind::Custom;
    case UIA_ButtonControlTypeId: return ElementKind::Button;
    case UIA_CalendarControlTypeId: return ElementKind::Calendar;
    case UIA_CheckBoxControlTypeId: return ElementKind::CheckBox;
    case UIA_ComboBoxControlTypeId: return ElementKind::ComboBox;
    case UIA_EditControlTypeId: return ElementKind::Edit;
    case UIA_HyperlinkControlTypeId: return ElementKind::Hyperlink;
    case UIA_ImageControlTypeId: return ElementKind::Image;
    case UIA_ListItemControlTypeId: return ElementKind::ListItem;
    case UIA_MenuControlTypeId: return ElementKind::Menu;
    case UIA_MenuBarControlTypeId: return ElementKind::MenuBar;
    case UIA_MenuItemControlTypeId: return ElementKind::MenuItem;
    case UIA_ProgressBarControlTypeId: return ElementKind::ProgressBar;
    case UIA_RadioButtonControlTypeId: return ElementKind::RadioButton;
    case UIA_ScrollBarControlTypeId: return ElementKind::ScrollBar;
    case UIA_SliderControlTypeId: return ElementKind::Slider;
    case UIA_SpinnerControlTypeId: return ElementKind::Spinner;
    case UIA_SplitButtonControlTypeId: return ElementKind::SplitButton;
    case UIA_StatusBarControlTypeId: return ElementKind::StatusBar;
    case UIA_TabControlTypeId: return ElementKind::Tab;
    case UIA_TabItemControlTypeId: return ElementKind::TabItem;
    case UIA_TextControlTypeId: return ElementKind::Text;
    case UIA_ThumbControlTypeId: return ElementKind::Thumb;
    case UIA_ToolBarControlTypeId: return ElementKind::ToolBar;
    case UIA_ToolTipControlTypeId: return ElementKind::ToolTip;
    case UIA_TreeItemControlTypeId: return ElementKind::TreeItem;
    case UIA_DataItemControlTypeId: return ElementKind::DataItem;
    case UIA_HeaderControlTypeId: return ElementKind::Header;
    case UIA_HeaderItemControlTypeId: return ElementKind::HeaderItem;
    case UIA_TitleBarControlTypeId: return ElementKind::TitleBar;
    case UIA_SeparatorControlTypeId: return ElementKind::Separator;
    case UIA_SemanticZoomControlTypeId: return ElementKind::SemanticZoom;
    case UIA_AppBarControlTypeId: return ElementKind::AppBar;
    default: return ElementKind::Other;
    }
}

long long RectArea(const RECT& rc) {
    return static_cast<long long>(rc.right - rc.left) * (rc.bottom - rc.top);
}

void NoteCandidate(DescentState& st) {
    // Deepest chain wins; on equal depth the one ending in the smaller rectangle.
    if (st.path.size() > st.best.size() ||
        (st.path.size() == st.best.size() && !st.path.empty() && RectArea(st.path.back().rect) < RectArea(st.best.back().rect))) {
        st.best = st.path;
        st.bestElements = CopyComPtrs(st.pathElements);
    }
}

// Depth-first through every child that contains the point. Several siblings can contain it (stacked
// panes, as in Chromium's window), and only one of them leads to the content, so each is followed.
void Descend(IUIAutomationElement* cur, DescentState& st) {
    if (static_cast<int>(st.path.size()) >= kMaxDepth || st.calls >= kMaxFindAllCalls ||
        std::chrono::steady_clock::now() >= st.deadline) {
        NoteCandidate(st);
        return;
    }
    ++st.calls;
    ComPtr<IUIAutomationElementArray> kids;
    if (FAILED(cur->FindAllBuildCache(TreeScope_Children, st.all, st.cache, kids.put())) || !kids) {
        NoteCandidate(st);
        return;
    }
    int count = 0;
    kids->get_Length(&count);
    struct Hit {
        ComPtr<IUIAutomationElement> el;
        ElementRect er{};
    };
    std::vector<Hit> hits;
    for (int i = 0; i < count; ++i) {
        ComPtr<IUIAutomationElement> kid;
        if (FAILED(kids->GetElement(i, kid.put())) || !kid) {
            continue;
        }
        BOOL offscreen = FALSE;
        kid->get_CachedIsOffscreen(&offscreen);
        RECT rc{};
        if (offscreen || FAILED(kid->get_CachedBoundingRectangle(&rc)) || !::PtInRect(&rc, st.pt) || RectArea(rc) <= 0) {
            continue;
        }
        CONTROLTYPEID controlType = 0;
        kid->get_CachedControlType(&controlType);
        Hit h;
        h.el = std::move(kid);
        h.er = ElementRect{rc, MapControlType(controlType)};
        hits.push_back(std::move(h));
    }
    if (hits.empty()) {
        NoteCandidate(st);
        return;
    }
    // Front-most (later) siblings first.
    int followed = 0;
    for (size_t i = hits.size(); i-- > 0 && followed < kMaxBranches;) {
        ++followed;
        st.path.push_back(hits[i].er);
        st.pathElements.push_back(std::move(hits[i].el));
        Descend(st.pathElements.back().p, st);
        st.pathElements.pop_back();
        st.path.pop_back();
    }
}

struct SafeArrayHolder {
    SAFEARRAY* p = nullptr;
    SafeArrayHolder() = default;
    SafeArrayHolder(const SafeArrayHolder&) = delete;
    SafeArrayHolder& operator=(const SafeArrayHolder&) = delete;
    ~SafeArrayHolder() {
        if (p) {
            ::SafeArrayDestroy(p);
        }
    }
};

bool RuntimeIdsEqual(SAFEARRAY* a, SAFEARRAY* b) noexcept {
    VARTYPE aType = VT_EMPTY;
    VARTYPE bType = VT_EMPTY;
    if (!a || !b || ::SafeArrayGetDim(a) != 1 || ::SafeArrayGetDim(b) != 1 ||
        FAILED(::SafeArrayGetVartype(a, &aType)) || FAILED(::SafeArrayGetVartype(b, &bType)) ||
        aType != VT_I4 || bType != VT_I4) {
        return false;
    }
    LONG aLo = 0, aHi = 0, bLo = 0, bHi = 0;
    if (FAILED(::SafeArrayGetLBound(a, 1, &aLo)) || FAILED(::SafeArrayGetUBound(a, 1, &aHi)) ||
        FAILED(::SafeArrayGetLBound(b, 1, &bLo)) || FAILED(::SafeArrayGetUBound(b, 1, &bHi)) ||
        aHi - aLo != bHi - bLo) {
        return false;
    }
    void* aData = nullptr;
    void* bData = nullptr;
    if (FAILED(::SafeArrayAccessData(a, &aData)) || FAILED(::SafeArrayAccessData(b, &bData))) {
        if (aData) {
            ::SafeArrayUnaccessData(a);
        }
        if (bData) {
            ::SafeArrayUnaccessData(b);
        }
        return false;
    }
    const bool equal = std::memcmp(aData, bData, static_cast<size_t>(aHi - aLo + 1) * sizeof(int)) == 0;
    ::SafeArrayUnaccessData(a);
    ::SafeArrayUnaccessData(b);
    return equal;
}

// One candidate chain plus the live elements behind it (parallel to rects), kept so the
// snapshot walk can start at the anchor element without another search. Exactly one of
// uiaElements / msaaElements is filled, matching the source of the chain.
struct ChainCandidate {
    std::vector<ElementRect> rects;
    std::vector<ComPtr<IUIAutomationElement>> uiaElements;
    std::vector<ComPtr<IAccessible>> msaaElements;
};

// Parent walk from an element already known to sit at the point up to the target window
// (one cross-process call per level, cached bounds / kind / offscreen / native handle).
// Succeeds (possibly with an empty descendant list, when the point is on the window
// itself) only when the walk reaches the target window. When the walk reaches another
// top-level window instead (the covering overlay), *hitOtherWindow is set so the caller
// can stop paying for the ElementFromPoint attempt on later points.
std::optional<ChainCandidate> ChainFromElementToTarget(
    IUIAutomationTreeWalker* walker, IUIAutomationCacheRequest* cache,
    IUIAutomationElement* root, HWND target, POINT pt, IUIAutomationElement* start,
    std::chrono::steady_clock::time_point deadline, bool* hitOtherWindow = nullptr) {
    if (!walker || !start) {
        return std::nullopt;
    }
    ComPtr<IUIAutomationElement> cur;
    cur.p = start;
    cur->AddRef();
    const auto reversed = [](std::vector<ElementRect> rectsInner,
                             std::vector<ComPtr<IUIAutomationElement>> elsInner) {
        std::reverse(rectsInner.begin(), rectsInner.end());
        std::reverse(elsInner.begin(), elsInner.end());
        ChainCandidate cand;
        cand.rects = std::move(rectsInner);
        cand.uiaElements = std::move(elsInner);
        return cand;
    };
    SafeArrayHolder rootId;
    root->GetRuntimeId(&rootId.p);  // may stay null; the window-handle check still applies
    std::vector<ElementRect> innerFirst;
    std::vector<ComPtr<IUIAutomationElement>> innerFirstEls;
    for (int depth = 0; depth < kMaxDepth && std::chrono::steady_clock::now() < deadline; ++depth) {
        SafeArrayHolder curId;
        if (SUCCEEDED(cur->GetRuntimeId(&curId.p)) && curId.p && RuntimeIdsEqual(rootId.p, curId.p)) {
            return reversed(std::move(innerFirst), std::move(innerFirstEls));  // the target window: stop below it
        }
        RECT rc{};
        BOOL offscreen = FALSE;
        CONTROLTYPEID controlType = 0;
        void* nativeHandle = nullptr;
        cur->get_CachedBoundingRectangle(&rc);
        cur->get_CachedIsOffscreen(&offscreen);
        cur->get_CachedControlType(&controlType);
        cur->get_CachedNativeWindowHandle(&nativeHandle);
        if (controlType == UIA_WindowControlTypeId && nativeHandle != nullptr) {
            if (nativeHandle == static_cast<void*>(target)) {
                return reversed(std::move(innerFirst), std::move(innerFirstEls));
            }
            if (hitOtherWindow) {
                *hitOtherWindow = true;
            }
            return std::nullopt;  // another top-level window (the capture overlay)
        }
        if (!offscreen && RectArea(rc) > 0 && ::PtInRect(&rc, pt)) {
            innerFirst.push_back(ElementRect{rc, MapControlType(controlType)});
            ComPtr<IUIAutomationElement> copy;
            copy.p = cur.p;
            copy.p->AddRef();
            innerFirstEls.push_back(std::move(copy));
        }
        ComPtr<IUIAutomationElement> parent;
        if (FAILED(walker->GetParentElementBuildCache(cur.p, cache, parent.put())) || !parent) {
            return std::nullopt;
        }
        cur = std::move(parent);
    }
    return std::nullopt;
}

// Cheap path: the innermost element at the point plus the parent walk above. Works only
// when nothing covers the point; while the capture overlay covers it the walk reaches the
// overlay window and fails fast (measured ~3-10 ms per point under a cover, so the caller
// latches it off after the first such failure for the rest of the helper session).
std::optional<ChainCandidate> QueryChainViaElementFromPoint(
    IUIAutomation* uia, IUIAutomationTreeWalker* walker, IUIAutomationCacheRequest* cache,
    IUIAutomationElement* root, HWND target, POINT pt,
    std::chrono::steady_clock::time_point deadline, bool* hitOtherWindow = nullptr) {
    if (!walker) {
        return std::nullopt;
    }
    ComPtr<IUIAutomationElement> cur;
    if (FAILED(uia->ElementFromPointBuildCache(pt, cache, cur.put())) || !cur) {
        return std::nullopt;
    }
    return ChainFromElementToTarget(walker, cache, root, target, pt, cur.p, deadline, hitOtherWindow);
}

// ---- z-order-independent hit test (MSAA anchored on the target window) ----------------------
// ElementFromPoint is global: under the topmost capture overlay it returns the overlay, never
// the target. MSAA hit testing is anchored instead: AccessibleObjectFromWindow on a window
// that belongs to the target (its deepest Win32 child under the point, or the target itself)
// plus recursive accHitTest finds the innermost accessible at the screen point regardless of
// what covers the point in z-order. The hit is converted back to a UIA element
// (ElementFromIAccessibleBuildCache, childId included for simple elements) and the parent
// walk above yields the chain; when conversion is refused (generic OLEACC objects of classic
// Win32 / XAML-island windows), the MSAA parent chain itself (accParent + accLocation +
// accRole) is the fallback chain. MSAA runs only here in the helper process (oleacc.dll is
// delay-loaded); the tray never calls it.

HWND DeepestChildHwnd(HWND target, POINT pt) {
    HWND cur = target;
    for (int depth = 0; depth < kMaxDepth; ++depth) {
        POINT client = pt;
        if (!::ScreenToClient(cur, &client)) {
            break;
        }
        HWND child = ::ChildWindowFromPointEx(
            cur, client, CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT | CWP_SKIPDISABLED);
        if (!child || child == cur) {
            child = ::RealChildWindowFromPoint(cur, client);
        }
        if (!child || child == cur) {
            break;
        }
        cur = child;
    }
    return cur;
}

ElementKind MapMsaaRole(long role) noexcept {
    switch (role) {
    case ROLE_SYSTEM_WINDOW:
    case ROLE_SYSTEM_DIALOG:
    case ROLE_SYSTEM_APPLICATION: return ElementKind::Window;
    case ROLE_SYSTEM_CLIENT:
    case ROLE_SYSTEM_PANE: return ElementKind::Pane;
    case ROLE_SYSTEM_DOCUMENT: return ElementKind::Document;
    case ROLE_SYSTEM_GROUPING: return ElementKind::Group;
    case ROLE_SYSTEM_LIST: return ElementKind::List;
    case ROLE_SYSTEM_OUTLINE: return ElementKind::Tree;
    case ROLE_SYSTEM_TABLE: return ElementKind::Table;
    case ROLE_SYSTEM_MENUPOPUP: return ElementKind::Menu;
    case ROLE_SYSTEM_PUSHBUTTON: return ElementKind::Button;
    case ROLE_SYSTEM_BUTTONDROPDOWN:
    case ROLE_SYSTEM_BUTTONMENU:
    case ROLE_SYSTEM_BUTTONDROPDOWNGRID:
    case ROLE_SYSTEM_SPLITBUTTON: return ElementKind::SplitButton;
    case ROLE_SYSTEM_CHECKBUTTON: return ElementKind::CheckBox;
    case ROLE_SYSTEM_RADIOBUTTON: return ElementKind::RadioButton;
    case ROLE_SYSTEM_TEXT:
    case ROLE_SYSTEM_STATICTEXT: return ElementKind::Text;
    case ROLE_SYSTEM_COMBOBOX:
    case ROLE_SYSTEM_DROPLIST: return ElementKind::ComboBox;
    case ROLE_SYSTEM_LISTITEM: return ElementKind::ListItem;
    case ROLE_SYSTEM_OUTLINEITEM: return ElementKind::TreeItem;
    case ROLE_SYSTEM_LINK: return ElementKind::Hyperlink;
    case ROLE_SYSTEM_GRAPHIC: return ElementKind::Image;
    case ROLE_SYSTEM_MENUITEM: return ElementKind::MenuItem;
    case ROLE_SYSTEM_TOOLBAR: return ElementKind::ToolBar;
    case ROLE_SYSTEM_TOOLTIP: return ElementKind::ToolTip;
    case ROLE_SYSTEM_PAGETAB:
    case ROLE_SYSTEM_PROPERTYPAGE: return ElementKind::TabItem;
    case ROLE_SYSTEM_COLUMNHEADER:
    case ROLE_SYSTEM_ROWHEADER: return ElementKind::HeaderItem;
    case ROLE_SYSTEM_CELL: return ElementKind::DataItem;
    case ROLE_SYSTEM_PROGRESSBAR: return ElementKind::ProgressBar;
    case ROLE_SYSTEM_SLIDER: return ElementKind::Slider;
    case ROLE_SYSTEM_SPINBUTTON: return ElementKind::Spinner;
    case ROLE_SYSTEM_STATUSBAR: return ElementKind::StatusBar;
    case ROLE_SYSTEM_SEPARATOR: return ElementKind::Separator;
    default: return ElementKind::Other;
    }
}

struct MsaaHit {
    ComPtr<IAccessible> inner;
    int childId = 0;  // CHILDID_SELF (0) for an object, else the simple-child id
};

bool HitTestMsaa(HWND anchor, POINT pt, std::chrono::steady_clock::time_point deadline,
                 MsaaHit& out) {
    ComPtr<IAccessible> acc;
    HRESULT hr = ::AccessibleObjectFromWindow(anchor, static_cast<DWORD>(OBJID_CLIENT), __uuidof(IAccessible),
                                              reinterpret_cast<void**>(acc.put()));
    if (FAILED(hr) || !acc) {
        ComPtr<IUnknown> unk;
        hr = ::AccessibleObjectFromWindow(anchor, static_cast<DWORD>(OBJID_CLIENT), __uuidof(IUnknown),
                                          reinterpret_cast<void**>(unk.put()));
        if (SUCCEEDED(hr) && unk) {
            unk->QueryInterface(__uuidof(IAccessible), reinterpret_cast<void**>(acc.put()));
        }
    }
    if (!acc) {
        return false;
    }
    ComPtr<IAccessible> curAcc;
    curAcc.p = acc.p;
    curAcc->AddRef();
    for (int depth = 0; depth < kMaxDepth && std::chrono::steady_clock::now() < deadline; ++depth) {
        VARIANT hit{};
        ::VariantInit(&hit);
        if (FAILED(curAcc->accHitTest(pt.x, pt.y, &hit))) {
            ::VariantClear(&hit);
            return false;
        }
        if (hit.vt == VT_DISPATCH && hit.pdispVal) {
            ComPtr<IAccessible> next;
            const HRESULT hrNext = hit.pdispVal->QueryInterface(
                __uuidof(IAccessible), reinterpret_cast<void**>(next.put()));
            ::VariantClear(&hit);
            if (FAILED(hrNext) || !next) {
                return false;
            }
            curAcc = std::move(next);
            continue;
        }
        if (hit.vt == VT_I4) {
            out.childId = static_cast<int>(hit.lVal);
        } else {
            out.childId = 0;  // VT_EMPTY: nothing below this object hit; it is the innermost
        }
        ::VariantClear(&hit);
        out.inner = std::move(curAcc);
        return true;
    }
    return false;
}

// MSAA parent chain (accParent / accLocation / accRole), outer to inner. Levels above the
// target window are kept raw; the tray-side chain builder clips them to the window and
// drops the window-equal ones.
ChainCandidate MsaaParentChain(const MsaaHit& hit, POINT pt,
                               std::chrono::steady_clock::time_point deadline) {
    ChainCandidate cand;
    std::vector<ElementRect> innerFirst;
    std::vector<ComPtr<IAccessible>> innerFirstAccs;
    if (!hit.inner) {
        return cand;
    }
    ComPtr<IAccessible> curAcc;
    curAcc.p = hit.inner.p;
    curAcc->AddRef();
    VARIANT child{};
    ::VariantInit(&child);
    child.vt = VT_I4;
    child.lVal = hit.childId;
    for (int depth = 0; depth < kMaxDepth && std::chrono::steady_clock::now() < deadline; ++depth) {
        RECT rc{};
        long role = -1;
        long w = 0;
        long h = 0;
        curAcc->accLocation(&rc.left, &rc.top, &w, &h, child);
        rc.right = rc.left + w;
        rc.bottom = rc.top + h;
        VARIANT roleVar{};
        ::VariantInit(&roleVar);
        if (SUCCEEDED(curAcc->get_accRole(child, &roleVar)) && roleVar.vt == VT_I4) {
            role = roleVar.lVal;
        }
        ::VariantClear(&roleVar);
        const bool leaf = innerFirst.empty();
        if (RectArea(rc) > 0 && (leaf || ::PtInRect(&rc, pt))) {
            innerFirst.push_back(ElementRect{rc, MapMsaaRole(role)});
            ComPtr<IAccessible> copy;
            copy.p = curAcc.p;
            copy.p->AddRef();
            innerFirstAccs.push_back(std::move(copy));
        }
        IDispatch* parent = nullptr;
        if (FAILED(curAcc->get_accParent(&parent)) || !parent) {
            if (parent) {
                parent->Release();
            }
            break;
        }
        ComPtr<IAccessible> parentAcc;
        const HRESULT hrParent = parent->QueryInterface(
            __uuidof(IAccessible), reinterpret_cast<void**>(parentAcc.put()));
        parent->Release();
        if (FAILED(hrParent) || !parentAcc) {
            break;
        }
        curAcc = std::move(parentAcc);
        ::VariantClear(&child);
        child.vt = VT_I4;
        child.lVal = 0;
    }
    ::VariantClear(&child);
    std::reverse(innerFirst.begin(), innerFirst.end());
    std::reverse(innerFirstAccs.begin(), innerFirstAccs.end());
    cand.rects = std::move(innerFirst);
    cand.msaaElements = std::move(innerFirstAccs);
    return cand;
}

void ConsiderMsaaChain(std::optional<ChainCandidate>& best, ChainCandidate cand) {
    if (cand.rects.empty()) {
        return;
    }
    if (!best) {
        best = std::move(cand);
        return;
    }
    const long long candArea = RectArea(cand.rects.back().rect);
    const long long bestArea = RectArea(best->rects.back().rect);
    if (candArea < bestArea || (candArea == bestArea && cand.rects.size() > best->rects.size())) {
        best = std::move(cand);
    }
}

// Anchored hit test at the deepest Win32 child of the target under the point, then at the
// target itself. Each hit is converted to UIA and walked to the target; a conversion the
// provider refuses falls back to that hit's MSAA parent chain. The best candidate (smallest
// innermost rectangle, then deepest) wins across anchors.
std::optional<ChainCandidate> QueryChainViaMsaa(
    IUIAutomation* uia, IUIAutomationTreeWalker* walker, IUIAutomationCacheRequest* cache,
    IUIAutomationElement* root, HWND target, POINT pt,
    std::chrono::steady_clock::time_point deadline) {
    std::optional<ChainCandidate> best;
    const HWND anchors[2] = {DeepestChildHwnd(target, pt), target};
    for (int i = 0; i < 2; ++i) {
        if (anchors[i] == nullptr || (i == 1 && anchors[1] == anchors[0]) ||
            std::chrono::steady_clock::now() >= deadline) {
            continue;
        }
        MsaaHit hit;
        if (!HitTestMsaa(anchors[i], pt, deadline, hit) || !hit.inner) {
            continue;
        }
        ComPtr<IUIAutomationElement> el;
        HRESULT hr = uia->ElementFromIAccessibleBuildCache(hit.inner.p, hit.childId, cache, el.put());
        if (FAILED(hr) || !el) {
            hr = uia->ElementFromIAccessible(hit.inner.p, hit.childId, el.put());
        }
        bool converted = false;
        if (SUCCEEDED(hr) && el && walker) {
            if (auto chain = ChainFromElementToTarget(walker, cache, root, target, pt, el.p, deadline)) {
                if (!chain->rects.empty()) {
                    ConsiderMsaaChain(best, std::move(*chain));
                    converted = true;
                }
                // An empty walk reached the target window itself from this anchor; let the
                // other anchor (or the descent) describe the point instead.
            }
        }
        if (!converted) {
            // Conversion refused, the walk failed, or it reached the window empty: this
            // hit's MSAA parent chain is still a candidate (the other anchor may beat it).
            ConsiderMsaaChain(best, MsaaParentChain(hit, pt, deadline));
        }
    }
    return best;
}

// ---- snapshot collection --------------------------------------------------------------------
// After the winning chain is known, walk the anchor subtree once (cached FindAll / MSAA
// children), keeping only elements near the query point, nearest first, under a count cap
// and a deadline close to the query deadline so the reply still lands inside the tray's
// timeout. The tray hit-tests this snapshot locally on the next moves.

bool RectsIntersect(const RECT& a, const RECT& b) noexcept {
    RECT inter{};
    return ::IntersectRect(&inter, &a, &b) != FALSE && inter.right > inter.left && inter.bottom > inter.top;
}

long long DistanceSqToRect(POINT pt, const RECT& rc) noexcept {
    const long long dx = pt.x < rc.left ? static_cast<long long>(rc.left - pt.x)
                                        : (pt.x >= rc.right ? static_cast<long long>(pt.x - rc.right + 1) : 0);
    const long long dy = pt.y < rc.top ? static_cast<long long>(rc.top - pt.y)
                                       : (pt.y >= rc.bottom ? static_cast<long long>(pt.y - rc.bottom + 1) : 0);
    return dx * dx + dy * dy;
}

RECT SnapshotNeighbourhood(POINT pt, const RECT& anchorRect) {
    RECT hood{pt.x - kSnapshotRadiusPx, pt.y - kSnapshotRadiusPx, pt.x + kSnapshotRadiusPx + 1,
              pt.y + kSnapshotRadiusPx + 1};
    RECT clipped{};
    if (RectArea(anchorRect) > 0 && ::IntersectRect(&clipped, &hood, &anchorRect) != FALSE) {
        return clipped;
    }
    return hood;
}

void CollectSnapshotViaUia(IUIAutomationElement* anchorEl, IUIAutomationCacheRequest* cache,
                           IUIAutomationCondition* all, const RECT& anchorRect, POINT pt,
                           std::chrono::steady_clock::time_point deadline,
                           std::vector<SnapshotEntry>& entries) {
    const RECT hood = SnapshotNeighbourhood(pt, anchorRect);
    const std::function<void(IUIAutomationElement*, int, int)> visit =
        [&](IUIAutomationElement* cur, int parentIdx, int depth) {
            if (depth >= kSnapshotMaxDepth || entries.size() >= kMaxSnapshotEntries ||
                std::chrono::steady_clock::now() >= deadline) {
                return;
            }
            ComPtr<IUIAutomationElementArray> kids;
            if (FAILED(cur->FindAllBuildCache(TreeScope_Children, all, cache, kids.put())) || !kids) {
                return;
            }
            int count = 0;
            kids->get_Length(&count);
            if (count > 4096) {
                count = 4096;
            }
            struct Hit {
                ComPtr<IUIAutomationElement> el;
                ElementRect er{};
                long long dist = 0;
            };
            std::vector<Hit> hits;
            for (int i = 0; i < count; ++i) {
                if ((i & 15) == 0 && std::chrono::steady_clock::now() >= deadline) {
                    break;
                }
                ComPtr<IUIAutomationElement> kid;
                if (FAILED(kids->GetElement(i, kid.put())) || !kid) {
                    continue;
                }
                BOOL offscreen = FALSE;
                kid->get_CachedIsOffscreen(&offscreen);
                RECT rc{};
                if (offscreen || FAILED(kid->get_CachedBoundingRectangle(&rc)) || RectArea(rc) <= 0 ||
                    !RectsIntersect(rc, hood) || (RectArea(anchorRect) > 0 && !RectsIntersect(rc, anchorRect))) {
                    continue;
                }
                CONTROLTYPEID controlType = 0;
                kid->get_CachedControlType(&controlType);
                Hit h;
                h.el = std::move(kid);
                h.er = ElementRect{rc, MapControlType(controlType)};
                h.dist = DistanceSqToRect(pt, rc);
                hits.push_back(std::move(h));
            }
            std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
                if (a.dist != b.dist) {
                    return a.dist < b.dist;
                }
                return RectArea(a.er.rect) < RectArea(b.er.rect);
            });
            for (Hit& h : hits) {
                if (entries.size() >= kMaxSnapshotEntries) {
                    return;
                }
                const int idx = static_cast<int>(entries.size());
                entries.push_back(SnapshotEntry{h.er.rect, h.er.kind, parentIdx});
                // Recurse only into containers and into the hit containing the point:
                // a sibling control's own children cannot change sibling hit-testing,
                // and skipping them keeps the walk (and wire) small.
                if (IsRegionElementKind(h.er.kind) || ::PtInRect(&h.er.rect, pt) != FALSE) {
                    visit(h.el.p, idx, depth + 1);
                }
            }
        };
    visit(anchorEl, 0, 0);
}

void CollectSnapshotViaMsaa(IAccessible* anchorAcc, const RECT& anchorRect, POINT pt,
                            std::chrono::steady_clock::time_point deadline,
                            std::vector<SnapshotEntry>& entries) {
    const RECT hood = SnapshotNeighbourhood(pt, anchorRect);
    const std::function<void(IAccessible*, int, int)> visit =
        [&](IAccessible* acc, int parentIdx, int depth) {
            if (depth >= kSnapshotMaxDepth || entries.size() >= kMaxSnapshotEntries ||
                std::chrono::steady_clock::now() >= deadline) {
                return;
            }
            long count = 0;
            if (FAILED(acc->get_accChildCount(&count)) || count <= 0) {
                return;
            }
            if (count > 4096) {
                count = 4096;
            }
            struct Hit {
                ComPtr<IAccessible> childAcc;
                RECT rc{};
                long role = -1;
                long long dist = 0;
            };
            std::vector<Hit> hits;
            for (long i = 1; i <= count; ++i) {
                // Each accChild call is cross-process and can block for tens of ms on a
                // slow provider; stop scanning at the deadline instead of after it.
                if (std::chrono::steady_clock::now() >= deadline) {
                    break;
                }
                // get_accChild takes the child VARIANT (VT_I4 id) and returns the child
                // dispatch, or null for a simple child addressed on this object itself.
                VARIANT childVar{};
                ::VariantInit(&childVar);
                childVar.vt = VT_I4;
                childVar.lVal = i;
                IDispatch* disp = nullptr;
                const HRESULT hrChild = acc->get_accChild(childVar, &disp);
                RECT rc{};
                long role = -1;
                ComPtr<IAccessible> childAcc;
                long w = 0, h = 0;
                if (hrChild == S_OK && disp) {
                    const HRESULT hrQ = disp->QueryInterface(
                        __uuidof(IAccessible), reinterpret_cast<void**>(childAcc.put()));
                    disp->Release();
                    if (FAILED(hrQ) || !childAcc) {
                        ::VariantClear(&childVar);
                        continue;
                    }
                    VARIANT self{};
                    ::VariantInit(&self);
                    self.vt = VT_I4;
                    self.lVal = 0;
                    childAcc->accLocation(&rc.left, &rc.top, &w, &h, self);
                    VARIANT roleVar{};
                    ::VariantInit(&roleVar);
                    if (SUCCEEDED(childAcc->get_accRole(self, &roleVar)) && roleVar.vt == VT_I4) {
                        role = roleVar.lVal;
                    }
                    ::VariantClear(&roleVar);
                    ::VariantClear(&self);
                } else {
                    if (disp) {
                        disp->Release();
                    }
                    acc->accLocation(&rc.left, &rc.top, &w, &h, childVar);
                    VARIANT roleVar{};
                    ::VariantInit(&roleVar);
                    if (SUCCEEDED(acc->get_accRole(childVar, &roleVar)) && roleVar.vt == VT_I4) {
                        role = roleVar.lVal;
                    }
                    ::VariantClear(&roleVar);
                }
                ::VariantClear(&childVar);
                rc.right = rc.left + w;
                rc.bottom = rc.top + h;
                if (RectArea(rc) <= 0 || !RectsIntersect(rc, hood) ||
                    (RectArea(anchorRect) > 0 && !RectsIntersect(rc, anchorRect))) {
                    continue;
                }
                Hit hit;
                hit.childAcc = std::move(childAcc);
                hit.rc = rc;
                hit.role = role;
                hit.dist = DistanceSqToRect(pt, rc);
                hits.push_back(std::move(hit));
            }
            std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
                if (a.dist != b.dist) {
                    return a.dist < b.dist;
                }
                return RectArea(a.rc) < RectArea(b.rc);
            });
            for (Hit& h : hits) {
                if (entries.size() >= kMaxSnapshotEntries) {
                    return;
                }
                const int idx = static_cast<int>(entries.size());
                entries.push_back(SnapshotEntry{h.rc, MapMsaaRole(h.role), parentIdx});
                if (h.childAcc &&
                    (IsRegionElementKind(MapMsaaRole(h.role)) || ::PtInRect(&h.rc, pt) != FALSE)) {
                    visit(h.childAcc.p, idx, depth + 1);
                }
            }
        };
    visit(anchorAcc, 0, 0);
}

// Identity of the anchor whose snapshot the helper last sent, so an unchanged anchor can
// skip the ~40-70 ms subtree re-collection: same target HWND, same anchor rect/kind and
// anchor path, and the same UIA runtime id when the anchor element has one (MSAA-only
// anchors fall back to rect + path). collectPt is where the sent snapshot was collected;
// the skip only applies inside that snapshot's neighbourhood, so far moves re-collect.
struct AnchorCacheKey {
    bool valid = false;
    HWND hwnd = nullptr;
    RECT anchorRect{};
    ElementKind anchorKind = ElementKind::Unknown;
    std::vector<ElementRect> anchorPath;
    bool hasRuntimeId = false;
    std::vector<int> runtimeId;
    bool hasCollectPt = false;
    POINT collectPt{};
};

bool AnchorKeysEqual(const AnchorCacheKey& a, const AnchorCacheKey& b) {
    if (!a.valid || !b.valid || a.hwnd != b.hwnd || a.anchorKind != b.anchorKind ||
        ::EqualRect(&a.anchorRect, &b.anchorRect) == FALSE ||
        a.anchorPath.size() != b.anchorPath.size()) {
        return false;
    }
    for (size_t i = 0; i < a.anchorPath.size(); ++i) {
        if (a.anchorPath[i].kind != b.anchorPath[i].kind ||
            ::EqualRect(&a.anchorPath[i].rect, &b.anchorPath[i].rect) == FALSE) {
            return false;
        }
    }
    return !(a.hasRuntimeId && b.hasRuntimeId) || a.runtimeId == b.runtimeId;
}

bool TryGetRuntimeId(IUIAutomationElement* el, std::vector<int>& out) {
    if (!el) {
        return false;
    }
    SafeArrayHolder arr;
    if (FAILED(el->GetRuntimeId(&arr.p)) || !arr.p) {
        return false;
    }
    VARTYPE vt = VT_EMPTY;
    LONG lo = 0, hi = 0;
    if (::SafeArrayGetDim(arr.p) != 1 || FAILED(::SafeArrayGetVartype(arr.p, &vt)) || vt != VT_I4 ||
        FAILED(::SafeArrayGetLBound(arr.p, 1, &lo)) || FAILED(::SafeArrayGetUBound(arr.p, 1, &hi))) {
        return false;
    }
    void* data = nullptr;
    if (FAILED(::SafeArrayAccessData(arr.p, &data)) || !data) {
        return false;
    }
    const auto* ints = static_cast<const int*>(data);
    out.assign(ints, ints + (hi - lo + 1));
    ::SafeArrayUnaccessData(arr.p);
    return true;
}

AnchorCacheKey ComputeAnchorKey(const ChainCandidate* winner, IUIAutomationElement* root, HWND target,
                                POINT pt) {
    AnchorCacheKey key;
    key.valid = true;
    key.hwnd = target;
    const std::vector<ElementRect>* rects = winner ? &winner->rects : nullptr;
    const int anchorIdx = rects ? SnapshotAnchorIndex(*rects) : -1;
    if (rects && anchorIdx >= 0) {
        key.anchorPath.assign(rects->begin(), rects->begin() + anchorIdx + 1);
        key.anchorRect = (*rects)[static_cast<size_t>(anchorIdx)].rect;
        key.anchorKind = (*rects)[static_cast<size_t>(anchorIdx)].kind;
    } else {
        key.anchorKind = ElementKind::Window;
        if (!::GetWindowRect(target, &key.anchorRect)) {
            key.anchorRect = RECT{pt.x, pt.y, pt.x + 1, pt.y + 1};
        }
    }
    // Runtime id of the anchor element itself: the winner's UIA element at the anchor
    // level, or the window root for a window anchor. MSAA-only anchors have none.
    IUIAutomationElement* anchorEl = nullptr;
    if (winner && anchorIdx >= 0 && anchorIdx < static_cast<int>(winner->uiaElements.size())) {
        anchorEl = winner->uiaElements[static_cast<size_t>(anchorIdx)].p;
    } else if (anchorIdx < 0) {
        anchorEl = root;
    }
    key.hasRuntimeId = TryGetRuntimeId(anchorEl, key.runtimeId);
    return key;
}

// Anchor-only snapshot (path + the single anchor entry): what a skipped re-collection
// sends, and the head CollectSnapshot extends when it really walks the subtree.
ElementSnapshot AnchorOnlySnapshot(const ChainCandidate* winner, HWND target, POINT pt) {
    ElementSnapshot snap;
    const AnchorCacheKey key = ComputeAnchorKey(winner, nullptr, target, pt);
    snap.anchorPath = key.anchorPath;
    snap.entries.push_back(SnapshotEntry{key.anchorRect, key.anchorKind, -1});
    return snap;
}

struct UiaQueryResult {
    std::vector<ElementRect> chain;
    ElementSnapshot snapshot;
    AnchorCacheKey anchorKey;
    bool snapshotCollected = false;
};

ElementSnapshot CollectSnapshot(const ChainCandidate* winner, IUIAutomationElement* root, HWND target,
                                IUIAutomationCacheRequest* cache, IUIAutomationCondition* all, POINT pt,
                                std::chrono::steady_clock::time_point queryDeadline) {
    const std::vector<ElementRect>* rects = winner ? &winner->rects : nullptr;
    const int anchorIdx = rects ? SnapshotAnchorIndex(*rects) : -1;
    ElementSnapshot snap = AnchorOnlySnapshot(winner, target, pt);
    const RECT anchorRect = snap.entries[0].rect;
    const auto now = std::chrono::steady_clock::now();
    const auto hardDeadline = queryDeadline + kSnapshotDeadlineSlack;
    if (now > hardDeadline) {
        return snap;  // anchor only: protects the tray's reply timeout on slow chains
    }
    const auto snapDeadline = (std::min)(now + kSnapshotBudget, hardDeadline);
    bool triedMsaaAnchor = false;
    if (winner && anchorIdx >= 0 && anchorIdx < static_cast<int>(winner->uiaElements.size()) &&
        winner->uiaElements[static_cast<size_t>(anchorIdx)] && cache && all) {
        CollectSnapshotViaUia(winner->uiaElements[static_cast<size_t>(anchorIdx)].p, cache, all,
                              anchorRect, pt, snapDeadline, snap.entries);
    } else if (winner && anchorIdx >= 0 && anchorIdx < static_cast<int>(winner->msaaElements.size()) &&
               winner->msaaElements[static_cast<size_t>(anchorIdx)]) {
        triedMsaaAnchor = true;
        CollectSnapshotViaMsaa(winner->msaaElements[static_cast<size_t>(anchorIdx)].p, anchorRect, pt,
                               snapDeadline, snap.entries);
    } else if (anchorIdx < 0 && winner && !winner->msaaElements.empty() && winner->msaaElements[0]) {
        triedMsaaAnchor = true;
        CollectSnapshotViaMsaa(winner->msaaElements[0].p, anchorRect, pt, snapDeadline, snap.entries);
    } else if (root && cache && all) {
        CollectSnapshotViaUia(root, cache, all, anchorRect, pt, snapDeadline, snap.entries);
    }
    // Generic OLEACC anchor objects (classic Win32 panes) often enumerate no children at
    // all. When the MSAA walk found nothing below the anchor, retry from the UIA window
    // root with a fresh slice of the remaining overall budget: its HWND-proxy tree still
    // lists the child controls.
    if (triedMsaaAnchor && snap.entries.size() < 2 && root && cache && all) {
        const auto fbNow = std::chrono::steady_clock::now();
        if (fbNow < hardDeadline) {
            const auto fbDeadline = (std::min)(fbNow + kSnapshotBudget, hardDeadline);
            CollectSnapshotViaUia(root, cache, all, anchorRect, pt, fbDeadline, snap.entries);
        }
    }
    return snap;
}

UiaQueryResult QueryUiaChain(IUIAutomation* uia, IUIAutomationCacheRequest* cache,
                             IUIAutomationCondition* all, IUIAutomationTreeWalker* walker,
                             HWND target, POINT pt,
                             std::chrono::steady_clock::time_point deadline, bool& pointPathUseless,
                             const AnchorCacheKey* lastSent, bool forceSnapshot) {
    ComPtr<IUIAutomationElement> root;
    if (FAILED(uia->ElementFromHandle(target, root.put())) || !root) {
        return {};
    }
    std::optional<ChainCandidate> winner;
    // The ElementFromPoint attempt only ever wins while nothing covers the point, which in
    // production is at most the first query of a session (the overlay then covers every
    // point). Measured under a cover it costs ~3-10 ms on every point and always fails, so
    // latch it off after the first failure for the rest of the helper session.
    if (!pointPathUseless) {
        auto viaPoint = QueryChainViaElementFromPoint(uia, walker, cache, root.p, target, pt, deadline);
        if (viaPoint) {
            winner = std::move(*viaPoint);
        } else {
            pointPathUseless = true;
        }
    }
    if (!winner) {
        // Under a covering window (the capture overlay) ElementFromPoint always fails above.
        // The anchored MSAA hit test finds the innermost element inside the target regardless
        // of z-order. A chain ending in a control is complete; a region-ending MSAA chain is
        // compared with the scoped descent below (the last fallback), which can reach deeper
        // leaves in trees whose MSAA view is coarse (measured: Edge page content, Explorer
        // tab bar), while the descent alone stays shallow in trees it cannot trigger or
        // afford to walk (measured: Explorer nav tree items via MSAA, Win32 dialogs).
        auto viaMsaa = QueryChainViaMsaa(uia, walker, cache, root.p, target, pt, deadline);
        if (viaMsaa && !viaMsaa->rects.empty() && IsControlElementKind(viaMsaa->rects.back().kind)) {
            winner = std::move(*viaMsaa);
        } else {
            DescentState st;
            st.cache = cache;
            st.all = all;
            st.pt = pt;
            st.deadline = deadline;
            Descend(root.p, st);
            ChainCandidate descentCand;
            descentCand.rects = st.best;
            descentCand.uiaElements = std::move(st.bestElements);
            if (viaMsaa && !viaMsaa->rects.empty()) {
                // The descent wins when it reached a strictly smaller leaf (raw depth alone is
                // misleading: MSAA parent chains carry window/client duplicate pairs).
                const long long msaaLeafArea = RectArea(viaMsaa->rects.back().rect);
                bool descentWins = false;
                if (!descentCand.rects.empty()) {
                    const long long descentLeafArea = RectArea(descentCand.rects.back().rect);
                    descentWins = descentLeafArea < msaaLeafArea ||
                                  (descentLeafArea == msaaLeafArea &&
                                   descentCand.rects.size() > viaMsaa->rects.size());
                }
                winner = descentWins ? std::move(descentCand) : std::move(*viaMsaa);
            } else {
                winner = std::move(descentCand);
            }
        }
    }
    UiaQueryResult result;
    if (winner) {
        result.chain = winner->rects;
    }
    result.anchorKey = ComputeAnchorKey(winner ? &*winner : nullptr, root.p, target, pt);
    // Skip the subtree walk (~40-70 ms) when the anchor is the one last sent, the tray did
    // not ask for a fresh snapshot, and this point lies in the neighbourhood the sent
    // snapshot was collected around: the tray keeps that snapshot (an anchor-only reply
    // never replaces it), and a far move re-collects around the new point instead. The
    // tray forces re-collection after it drops the snapshot (window change, desktop gap,
    // new overlay session is a new helper anyway) via kWireRequestWantSnapshot.
    const bool sameAnchor = lastSent != nullptr && AnchorKeysEqual(*lastSent, result.anchorKey);
    const RECT collectedHood =
        SnapshotNeighbourhood(lastSent ? lastSent->collectPt : pt, result.anchorKey.anchorRect);
    const bool inCollectedHood =
        sameAnchor && lastSent->hasCollectPt && ::PtInRect(&collectedHood, pt) != FALSE;
    if (!forceSnapshot && inCollectedHood) {
        result.snapshot = AnchorOnlySnapshot(winner ? &*winner : nullptr, target, pt);
        result.snapshotCollected = false;
    } else {
        result.snapshot =
            CollectSnapshot(winner ? &*winner : nullptr, root.p, target, cache, all, pt, deadline);
        result.snapshotCollected = true;
    }
    return result;
}

// Chromium-based browsers (Chrome, Edge, Electron) only build the web-content accessibility tree
// once a UI Automation client is listening for events. A no-op focus handler is that signal; it
// lives only as long as the helper process.
class NoopFocusHandler final : public IUIAutomationFocusChangedEventHandler {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IUIAutomationFocusChangedEventHandler)) {
            *ppv = static_cast<IUIAutomationFocusChangedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++refs_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG n = --refs_;
        if (n == 0) {
            delete this;
        }
        return static_cast<ULONG>(n);
    }
    HRESULT STDMETHODCALLTYPE HandleFocusChangedEvent(IUIAutomationElement*) override { return S_OK; }

private:
    ~NoopFocusHandler() = default;
    std::atomic<LONG> refs_{1};
};

bool ReadExact(HANDLE h, void* buf, DWORD size) {
    auto* p = static_cast<uint8_t*>(buf);
    while (size > 0) {
        DWORD got = 0;
        if (!::ReadFile(h, p, size, &got, nullptr) || got == 0) {
            return false;
        }
        p += got;
        size -= got;
    }
    return true;
}

bool WriteExact(HANDLE h, const void* buf, DWORD size) {
    const auto* p = static_cast<const uint8_t*>(buf);
    while (size > 0) {
        DWORD put = 0;
        if (!::WriteFile(h, p, size, &put, nullptr) || put == 0) {
            return false;
        }
        p += put;
        size -= put;
    }
    return true;
}

void HelperLoop(HANDLE in, HANDLE out) {
    const bool comOk = SUCCEEDED(::CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    ComPtr<IUIAutomation> uia;
    ComPtr<IUIAutomationCacheRequest> cache;
    ComPtr<IUIAutomationCondition> all;
    ComPtr<IUIAutomationTreeWalker> walker;
    if (comOk &&
        SUCCEEDED(::CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                                     __uuidof(IUIAutomation), reinterpret_cast<void**>(uia.put()))) &&
        uia) {
        ComPtr<IUIAutomation6> uia6;
        if (SUCCEEDED(uia->QueryInterface(__uuidof(IUIAutomation6), reinterpret_cast<void**>(uia6.put()))) && uia6) {
            uia6->put_ConnectionTimeout(150);
            uia6->put_TransactionTimeout(300);
        }
        if (FAILED(uia->CreateCacheRequest(cache.put())) || !cache ||
            FAILED(uia->CreateTrueCondition(all.put())) || !all) {
            cache.reset();
            all.reset();
            uia.reset();
        } else {
            cache->AddProperty(UIA_BoundingRectanglePropertyId);
            cache->AddProperty(UIA_IsOffscreenPropertyId);
            cache->AddProperty(UIA_ControlTypePropertyId);
            cache->AddProperty(UIA_NativeWindowHandlePropertyId);
            // The parent-walk walker (a true condition traverses every element); a
            // failed walker only disables the cheap ElementFromPoint path.
            uia->CreateTreeWalker(all.p, walker.put());
            if (auto* handler = new (std::nothrow) NoopFocusHandler()) {
                uia->AddFocusChangedEventHandler(nullptr, handler);
                handler->Release();
            }
        }
    }
    bool pointPathUseless = false;
    AnchorCacheKey lastSent;
    for (;;) {
        WireRequest req;
        if (!ReadExact(in, &req, sizeof(req)) || req.magic != kWireMagic) {
            break;  // parent closed the pipe (or is gone)
        }
        UiaQueryResult query;
        if (uia && cache && all) {
            query = QueryUiaChain(uia.p, cache.p, all.p, walker ? walker.p : nullptr,
                                  reinterpret_cast<HWND>(static_cast<uintptr_t>(req.hwnd)),
                                  POINT{req.x, req.y}, std::chrono::steady_clock::now() + kQueryBudget,
                                  pointPathUseless, lastSent.valid ? &lastSent : nullptr,
                                  (req.reserved & kWireRequestWantSnapshot) != 0);
            if (query.anchorKey.valid) {
                if (query.snapshotCollected) {
                    lastSent = query.anchorKey;
                    lastSent.hasCollectPt = true;
                    lastSent.collectPt = POINT{req.x, req.y};
                } else if (!AnchorKeysEqual(lastSent, query.anchorKey)) {
                    lastSent = query.anchorKey;  // no collect point until a real walk sends one
                }
                // Skipped re-collection with the same key: keep the original collect point.
            }
        }
        std::vector<ElementRect>& elements = query.chain;
        const int anchorIndex = SnapshotAnchorIndex(elements);
        if (elements.size() > kMaxWireRects) {
            elements.resize(kMaxWireRects);
        }
        std::vector<WireElement> wire(elements.size());
        for (size_t i = 0; i < elements.size(); ++i) {
            wire[i].rc = elements[i].rect;
            wire[i].kind = static_cast<int32_t>(elements[i].kind);
        }
        std::vector<SnapshotEntry>& snapEntries = query.snapshot.entries;
        if (snapEntries.size() > kMaxSnapshotEntries) {
            snapEntries.resize(kMaxSnapshotEntries);
        }
        if (anchorIndex >= static_cast<int>(elements.size())) {
            snapEntries.clear();  // anchor fell outside the truncated chain: no usable snapshot
        }
        std::vector<WireSnapshotElement> snapWire(snapEntries.size());
        for (size_t i = 0; i < snapEntries.size(); ++i) {
            snapWire[i].rc = snapEntries[i].rect;
            snapWire[i].kind = static_cast<int32_t>(snapEntries[i].kind);
            snapWire[i].parent = snapEntries[i].parent;
        }
        WireReplyHeader header;
        header.chainCount = static_cast<uint32_t>(wire.size());
        header.snapshotCount = static_cast<uint32_t>(snapWire.size());
        header.anchorIndex = anchorIndex;
        if (!WriteExact(out, &header, sizeof(header)) ||
            (!wire.empty() &&
             !WriteExact(out, wire.data(), static_cast<DWORD>(wire.size() * sizeof(WireElement)))) ||
            (!snapWire.empty() &&
             !WriteExact(out, snapWire.data(), static_cast<DWORD>(snapWire.size() * sizeof(WireSnapshotElement))))) {
            break;
        }
    }

    if (uia) {
        uia->RemoveAllEventHandlers();
    }
    walker.reset();
    all.reset();
    cache.reset();
    uia.reset();
    if (comOk) {
        ::CoUninitialize();
    }
}

// ---- tray side: helper process session -------------------------------------------------------

struct HelperSession {
    HANDLE process = nullptr;
    HANDLE toChild = nullptr;    // child's stdin (write end)
    HANDLE fromChild = nullptr;  // child's stdout (read end)
    bool firstReplyDone = false;

    bool Alive() const { return process && ::WaitForSingleObject(process, 0) == WAIT_TIMEOUT; }

    void Close() {
        if (toChild) {
            ::CloseHandle(toChild);  // EOF makes the child leave its loop and exit
            toChild = nullptr;
        }
        if (process) {
            if (::WaitForSingleObject(process, static_cast<DWORD>(kChildExitWait.count())) != WAIT_OBJECT_0) {
                ::TerminateProcess(process, 1);  // the helper this session started
            }
            ::CloseHandle(process);
            process = nullptr;
        }
        if (fromChild) {
            ::CloseHandle(fromChild);
            fromChild = nullptr;
        }
    }
};

bool SpawnHelper(HelperSession& s) {
    wchar_t guard[4]{};
    if (::GetEnvironmentVariableW(kChildGuardEnv, guard, 4) > 0) {
        return false;  // never start a helper from a helper (or from a mis-pointed test binary)
    }
    std::wstring exe = g_helperExeOverride;
    if (exe.empty()) {
        wchar_t path[MAX_PATH]{};
        const DWORD n = ::GetModuleFileNameW(nullptr, path, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) {
            return false;
        }
        exe = path;
    }

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE inRead = nullptr, inWrite = nullptr, outRead = nullptr, outWrite = nullptr;
    if (!::CreatePipe(&inRead, &inWrite, &sa, 0)) {
        return false;
    }
    // The reply pipe is a uniquely named pipe whose tray read end (the server) is opened
    // FILE_FLAG_OVERLAPPED: ReadWithTimeout's deadline, stop check and CancelIoEx can only
    // work on an overlapped handle (a synchronous anonymous pipe blocks in ReadFile until
    // the bytes arrive, however long that takes). The helper's write end is a plain
    // synchronous client handle, inheritable like the request pipe's read end.
    static std::atomic<uint32_t> pipeCounter{0};
    for (int attempt = 0; attempt < 8 && outRead == nullptr; ++attempt) {
        const std::wstring name = L"\\\\.\\pipe\\PellicElementProbe-" +
                                  std::to_wstring(::GetCurrentProcessId()) + L"-" +
                                  std::to_wstring(::GetTickCount64()) + L"-" +
                                  std::to_wstring(pipeCounter.fetch_add(1));
        outRead = ::CreateNamedPipeW(name.c_str(),
                                     PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED |
                                         FILE_FLAG_FIRST_PIPE_INSTANCE,
                                     PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 65536, 0,
                                     nullptr);
        if (outRead != nullptr && outRead != INVALID_HANDLE_VALUE) {
            outWrite = ::CreateFileW(name.c_str(), GENERIC_WRITE, 0, &sa, OPEN_EXISTING,
                                     FILE_ATTRIBUTE_NORMAL, nullptr);
            if (outWrite == INVALID_HANDLE_VALUE) {
                outWrite = nullptr;
            }
            break;
        }
        outRead = nullptr;
        if (::GetLastError() != ERROR_ACCESS_DENIED) {
            break;  // not a name collision: retrying cannot help
        }
    }
    if (!outRead || !outWrite) {
        ::CloseHandle(inRead);
        ::CloseHandle(inWrite);
        if (outRead) {
            ::CloseHandle(outRead);
        }
        if (outWrite) {
            ::CloseHandle(outWrite);
        }
        return false;
    }
    ::SetHandleInformation(inWrite, HANDLE_FLAG_INHERIT, 0);
    ::SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);

    // Only the two pipe ends are inherited.
    SIZE_T attrSize = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<uint8_t> attrBuf(attrSize);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
    HANDLE inherit[2] = {inRead, outWrite};
    bool ok = ::InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize) != FALSE;
    if (ok) {
        ok = ::UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof(inherit),
                                         nullptr, nullptr) != FALSE;
    }

    PROCESS_INFORMATION pi{};
    if (ok) {
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = inRead;
        si.StartupInfo.hStdOutput = outWrite;
        si.StartupInfo.hStdError = outWrite;
        si.lpAttributeList = attrs;
        std::wstring cmd = L"\"" + exe + L"\" " + kElementProbeSwitch;
        // The child's environment is ours plus the guard that stops a helper from spawning helpers.
        std::wstring env;
        if (LPWCH block = ::GetEnvironmentStringsW()) {
            const wchar_t* q = block;
            while (*q) {
                const size_t len = std::wcslen(q) + 1;
                env.append(q, len);
                q += len;
            }
            ::FreeEnvironmentStringsW(block);
        }
        env += std::wstring(kChildGuardEnv) + L"=1";
        env.push_back(L'\0');
        env.push_back(L'\0');
        ok = ::CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                              EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW |
                                  CREATE_UNICODE_ENVIRONMENT,
                              env.data(), nullptr, &si.StartupInfo, &pi) != FALSE;
    }
    if (attrSize) {
        ::DeleteProcThreadAttributeList(attrs);
    }
    ::CloseHandle(inRead);
    ::CloseHandle(outWrite);
    if (!ok) {
        ::CloseHandle(inWrite);
        ::CloseHandle(outRead);
        return false;
    }
    ::CloseHandle(pi.hThread);
    s.process = pi.hProcess;
    s.toChild = inWrite;
    s.fromChild = outRead;
    return true;
}

}  // namespace

struct ElementProbe::State {
    std::mutex mutex;
    std::condition_variable cv;
    struct PendingRequest {
        HWND hwnd = nullptr;
        POINT pt{};
        bool wantSnapshot = false;
    };
    std::optional<PendingRequest> pending;
    std::optional<ElementProbeResult> result;
    std::atomic<bool> stop{false};
    bool done = false;
    HWND notify = nullptr;
    UINT resultMsg = 0;
};

namespace {

// Reads exactly `size` bytes with a deadline. The previous PeekNamedPipe + Sleep(1) poll
// quantized every reply to the 15.6 ms timer tick (~7-14 ms measured overhead per answer);
// an overlapped read wakes the instant the helper's bytes land instead. The handle must be
// opened FILE_FLAG_OVERLAPPED (the named reply pipe in SpawnHelper): on a synchronous
// handle ReadFile ignores the OVERLAPPED and blocks past the deadline, the stop flag and
// CancelIoEx, so a hung helper would wedge the worker forever.
bool ReadWithTimeout(HANDLE h, void* buf, DWORD size, ElementProbe::State& st,
                     std::chrono::milliseconds timeout) {
    if (size == 0) {
        return true;
    }
    HANDLE ev = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) {
        return false;
    }
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    auto* p = static_cast<uint8_t*>(buf);
    DWORD total = 0;
    bool ok = false;
    while (total < size) {
        DWORD got = 0;
        ::ResetEvent(ev);
        OVERLAPPED ov{};
        ov.hEvent = ev;
        const BOOL rd = ::ReadFile(h, p + total, size - total, &got, &ov);
        if (!rd) {
            if (::GetLastError() != ERROR_IO_PENDING) {
                break;
            }
            bool completed = false;
            while (!completed) {
                const auto now = std::chrono::steady_clock::now();
                if (st.stop.load() || now >= deadline) {
                    ::CancelIoEx(h, &ov);
                    ::WaitForSingleObject(ev, 100);
                    break;
                }
                const long long remaining =
                    std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
                const DWORD waitMs = static_cast<DWORD>((std::min)(remaining, 20LL));
                const DWORD dw = ::WaitForSingleObject(ev, waitMs);
                if (dw == WAIT_OBJECT_0) {
                    completed = true;
                } else if (dw != WAIT_TIMEOUT) {
                    break;
                }
            }
            if (!completed || !::GetOverlappedResult(h, &ov, &got, TRUE)) {
                break;
            }
        }
        if (got == 0) {
            break;
        }
        total += got;
    }
    ok = total == size;
    ::CloseHandle(ev);
    return ok;
}

struct HelperReply {
    std::vector<ElementRect> elements;
    ElementSnapshot snapshot;
};

// One round trip; nullopt when the helper failed (it is closed by the caller).
std::optional<HelperReply> AskHelper(HelperSession& s, ElementProbe::State& st, HWND hwnd, POINT pt,
                                     bool wantSnapshot) {
    WireRequest req;
    req.reserved = wantSnapshot ? kWireRequestWantSnapshot : 0;
    req.hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd));
    req.x = pt.x;
    req.y = pt.y;
    if (!WriteExact(s.toChild, &req, sizeof(req))) {
        return std::nullopt;
    }
    const auto timeout = s.firstReplyDone ? kReplyTimeout : kFirstReplyTimeout;
    WireReplyHeader header;
    if (!ReadWithTimeout(s.fromChild, &header, sizeof(header), st, timeout) ||
        header.chainCount > kMaxWireRects || header.snapshotCount > kMaxSnapshotEntries) {
        return std::nullopt;
    }
    std::vector<WireElement> wire(header.chainCount);
    if (header.chainCount > 0 &&
        !ReadWithTimeout(s.fromChild, wire.data(),
                         static_cast<DWORD>(header.chainCount * sizeof(WireElement)), st, kReplyTimeout)) {
        return std::nullopt;
    }
    std::vector<WireSnapshotElement> snapWire(header.snapshotCount);
    if (header.snapshotCount > 0 &&
        !ReadWithTimeout(s.fromChild, snapWire.data(),
                         static_cast<DWORD>(header.snapshotCount * sizeof(WireSnapshotElement)), st,
                         kReplyTimeout)) {
        return std::nullopt;
    }
    s.firstReplyDone = true;
    HelperReply reply;
    reply.elements.reserve(header.chainCount);
    for (const WireElement& w : wire) {
        reply.elements.push_back(ElementRect{w.rc, KindFromWire(w.kind)});
    }
    // Rebuild the snapshot (anchor path is the chain prefix up to the anchor); drop it
    // whole when the wire shape is not a preorder tree under a parentless anchor.
    if (header.snapshotCount > 0 && header.anchorIndex >= -1 &&
        (header.anchorIndex < 0 || header.anchorIndex < static_cast<int>(reply.elements.size()))) {
        bool shapeOk = !snapWire.empty() && snapWire[0].parent == -1;
        for (size_t i = 1; shapeOk && i < snapWire.size(); ++i) {
            shapeOk = snapWire[i].parent >= 0 && snapWire[i].parent < static_cast<int>(i);
        }
        if (shapeOk) {
            ElementSnapshot& snap = reply.snapshot;
            if (header.anchorIndex >= 0) {
                snap.anchorPath.assign(reply.elements.begin(),
                                       reply.elements.begin() + header.anchorIndex + 1);
            }
            snap.entries.reserve(snapWire.size());
            for (const WireSnapshotElement& w : snapWire) {
                snap.entries.push_back(
                    SnapshotEntry{w.rc, KindFromWire(w.kind), static_cast<int>(w.parent)});
            }
        }
    }
    return reply;
}

// Tray-side snapshot for the Win32 fallback path (helper dead or UIA empty): the anchor
// child's descendant windows near the point, so classic dialogs stay instant even then.
// Descent windows are all Pane kind, mirroring QueryWin32ChildChain.
struct Win32SnapshotCtx {
    HWND anchor = nullptr;
    RECT hood{};
    ElementSnapshot* snap = nullptr;
    std::vector<std::pair<HWND, int>> byHwnd;
};

BOOL CALLBACK Win32SnapshotEnumCb(HWND h, LPARAM lp) {
    auto* ctx = reinterpret_cast<Win32SnapshotCtx*>(lp);
    if (ctx->snap->entries.size() >= kMaxSnapshotEntries) {
        return FALSE;
    }
    if (!::IsWindowVisible(h)) {
        return TRUE;
    }
    RECT rc{};
    if (!::GetWindowRect(h, &rc) || RectArea(rc) <= 0 || !RectsIntersect(rc, ctx->hood)) {
        return TRUE;
    }
    // Nearest kept ancestor (the direct parent may have been filtered out).
    int parentIdx = 0;
    for (HWND p = ::GetParent(h); p && p != ctx->anchor; p = ::GetParent(p)) {
        bool found = false;
        for (const auto& [hw, idx] : ctx->byHwnd) {
            if (hw == p) {
                parentIdx = idx;
                found = true;
                break;
            }
        }
        if (found) {
            break;
        }
    }
    const int idx = static_cast<int>(ctx->snap->entries.size());
    ctx->snap->entries.push_back(SnapshotEntry{rc, ElementKind::Pane, parentIdx});
    ctx->byHwnd.push_back({h, idx});
    return TRUE;
}

ElementSnapshot BuildWin32Snapshot(HWND target, POINT pt, const std::vector<ElementRect>& chainRects) {
    ElementSnapshot snap;
    if (!target || !::IsWindow(target)) {
        return snap;
    }
    std::vector<HWND> pathHwnds;
    std::vector<RECT> pathRects;
    HWND parent = target;
    for (int depth = 0; depth < kMaxDepth; ++depth) {
        POINT client = pt;
        if (!::ScreenToClient(parent, &client)) {
            break;
        }
        HWND child = ::ChildWindowFromPointEx(parent, client, CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT);
        if (!child || child == parent) {
            break;
        }
        RECT rc{};
        if (!::GetWindowRect(child, &rc)) {
            break;
        }
        pathHwnds.push_back(child);
        pathRects.push_back(rc);
        parent = child;
    }
    const int anchorIdx = SnapshotAnchorIndex(chainRects);
    const bool hasAnchor = anchorIdx >= 0 && anchorIdx < static_cast<int>(pathHwnds.size());
    const HWND anchorHwnd = hasAnchor ? pathHwnds[static_cast<size_t>(anchorIdx)] : target;
    RECT anchorRect{};
    if (hasAnchor) {
        anchorRect = pathRects[static_cast<size_t>(anchorIdx)];
    } else if (!::GetWindowRect(anchorHwnd, &anchorRect)) {
        return snap;
    }
    if (hasAnchor) {
        const int keep = (std::min)(anchorIdx + 1, static_cast<int>(chainRects.size()));
        snap.anchorPath.assign(chainRects.begin(), chainRects.begin() + keep);
    }
    snap.entries.push_back(
        SnapshotEntry{anchorRect, hasAnchor ? ElementKind::Pane : ElementKind::Window, -1});
    Win32SnapshotCtx ctx;
    ctx.anchor = anchorHwnd;
    ctx.hood = SnapshotNeighbourhood(pt, anchorRect);
    ctx.snap = &snap;
    ctx.byHwnd.push_back({anchorHwnd, 0});
    ::EnumChildWindows(anchorHwnd, Win32SnapshotEnumCb, reinterpret_cast<LPARAM>(&ctx));
    return snap;
}

void WorkerMain(std::shared_ptr<ElementProbe::State> st) {
    HelperSession session;
    bool helperTried = false;
    HWND lastHwnd = nullptr;

    for (;;) {
        HWND hwnd = nullptr;
        POINT pt{};
        bool wantSnapshot = false;
        {
            std::unique_lock<std::mutex> lock(st->mutex);
            st->cv.wait(lock, [&] { return st->stop.load() || st->pending.has_value(); });
            if (st->stop.load()) {
                break;
            }
            hwnd = st->pending->hwnd;
            pt = st->pending->pt;
            // A new target window always wants a fresh snapshot (the helper's cache is
            // keyed by window, and the overlay dropped the previous window's snapshot);
            // the overlay additionally asks whenever it holds no usable snapshot.
            wantSnapshot = st->pending->wantSnapshot || hwnd != lastHwnd;
            lastHwnd = hwnd;
            st->pending.reset();
        }

        // The helper starts with the first request (never for synthetic windows without an HWND).
        if (!helperTried) {
            helperTried = true;
            if (!SpawnHelper(session)) {
                session = HelperSession{};
            }
        }

        ElementProbeResult res;
        res.hwnd = hwnd;
        res.point = pt;
        if (session.process) {
            if (auto reply = AskHelper(session, *st, hwnd, pt, wantSnapshot)) {
                res.elements = std::move(reply->elements);
                res.snapshot = std::move(reply->snapshot);
                // Classic Win32 anchors often enumerate no MSAA children (measured: the
                // helper snapshot stays anchor-only while its UIA retry also times out).
                // Fall back to the local Win32 descendant snapshot when it provably
                // describes the same subtree: either the anchor rectangles are exactly
                // equal, or the Win32 walk is window-anchored and its deepest entry at
                // the query point is exactly the helper chain's leaf rectangle (the
                // leaf is a real child window, as in classic dialogs).
                if (res.snapshot.entries.size() < 2 && !res.snapshot.anchorPath.empty()) {
                    ElementSnapshot winSnap = BuildWin32Snapshot(hwnd, pt, res.elements);
                    bool anchorMatches = !winSnap.anchorPath.empty() &&
                                         ::EqualRect(&winSnap.anchorPath.back().rect,
                                                     &res.snapshot.anchorPath.back().rect) != FALSE;
                    bool leafMatches = false;
                    if (winSnap.anchorPath.empty() && !res.elements.empty()) {
                        const int best = FindSnapshotEntryAt(winSnap, pt);
                        leafMatches = best >= 0 &&
                                      ::EqualRect(&winSnap.entries[static_cast<size_t>(best)].rect,
                                                  &res.elements.back().rect) != FALSE;
                    }
                    if (winSnap.entries.size() >= 2 && (anchorMatches || leafMatches)) {
                        res.snapshot = std::move(winSnap);
                    }
                }
            } else {
                session.Close();  // hung, crashed or unreadable: Win32 children only from now on
            }
        }
        if (st->stop.load()) {
            break;
        }
        if (res.elements.empty()) {
            res.elements = QueryWin32ChildChain(hwnd, pt);
            res.snapshot = BuildWin32Snapshot(hwnd, pt, res.elements);
        }

        HWND notify = nullptr;
        UINT msg = 0;
        {
            std::lock_guard<std::mutex> lock(st->mutex);
            if (st->stop.load()) {
                break;
            }
            st->result = std::move(res);
            notify = st->notify;
            msg = st->resultMsg;
        }
        if (notify) {
            ::PostMessageW(notify, msg, 0, 0);
        }
    }

    session.Close();
    {
        std::lock_guard<std::mutex> lock(st->mutex);
        st->done = true;
    }
    st->cv.notify_all();
}

}  // namespace

std::vector<ElementRect> QueryWin32ChildChain(HWND targetWindow, POINT screenPt) {
    std::vector<ElementRect> rects;
    if (!targetWindow || !::IsWindow(targetWindow)) {
        return rects;
    }
    HWND parent = targetWindow;
    for (int depth = 0; depth < kMaxDepth; ++depth) {
        POINT client = screenPt;
        if (!::ScreenToClient(parent, &client)) {
            break;
        }
        HWND child = ::ChildWindowFromPointEx(parent, client, CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT);
        if (!child || child == parent) {
            break;
        }
        RECT rc{};
        if (!::GetWindowRect(child, &rc)) {
            break;
        }
        rects.push_back(ElementRect{rc, ElementKind::Pane});
        parent = child;
    }
    return rects;
}

int RunElementProbeHelper() {
    HANDLE in = ::GetStdHandle(STD_INPUT_HANDLE);
    HANDLE out = ::GetStdHandle(STD_OUTPUT_HANDLE);
    if (!in || in == INVALID_HANDLE_VALUE || !out || out == INVALID_HANDLE_VALUE) {
        return 1;
    }
    // A fresh thread gives UI Automation a plain MTA apartment (the main thread is an STA).
    std::thread worker(HelperLoop, in, out);
    worker.join();
    return 0;
}

void SetElementProbeHelperExeForTest(const std::wstring& exePath) {
    g_helperExeOverride = exePath;
}

ElementProbe::ElementProbe() = default;

ElementProbe::~ElementProbe() {
    Stop();
}

bool ElementProbe::Start(HWND notify, UINT resultMsg) {
    Stop();
    auto st = std::make_shared<State>();
    st->notify = notify;
    st->resultMsg = resultMsg;
    try {
        std::thread(WorkerMain, st).detach();
    } catch (...) {
        return false;
    }
    state_ = std::move(st);
    return true;
}

void ElementProbe::Request(HWND targetWindow, POINT screenPt, bool wantSnapshot) {
    if (!state_ || !targetWindow) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->stop.load()) {
            return;
        }
        state_->pending = State::PendingRequest{targetWindow, screenPt, wantSnapshot};
    }
    state_->cv.notify_all();
}

bool ElementProbe::TakeResult(ElementProbeResult& out) {
    if (!state_) {
        return false;
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (!state_->result) {
        return false;
    }
    out = std::move(*state_->result);
    state_->result.reset();
    return true;
}

void ElementProbe::Stop() {
    if (!state_) {
        return;
    }
    std::shared_ptr<State> st = std::move(state_);
    std::unique_lock<std::mutex> lock(st->mutex);
    st->stop.store(true);
    st->pending.reset();
    st->notify = nullptr;
    st->cv.notify_all();
    // Short bounded wait so closing the overlay never stalls: the worker closes the helper's pipe (it exits) and finishes alone if
    // it is slower than this.
    st->cv.wait_for(lock, kStopWait, [&] { return st->done; });
}

bool ElementProbe::IsRunning() const noexcept {
    return state_ != nullptr;
}

}  // namespace pellic
