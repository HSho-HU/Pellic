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
// Whole-query budget across all descent levels. One cross-process cache build can take
// ~650 ms by itself (plain Win32 windows), so a 400 ms budget aborted the descent before
// level 2 and no smaller ancestor was ever sent. Keep it under the tray's reply timeout
// (1500 ms): the overlay keeps showing the previous chain meanwhile, so a longer budget
// only delays the new chain, never blocks hover.
constexpr auto kQueryBudget = std::chrono::milliseconds(1200);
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

// ---- helper process side: UI Automation ------------------------------------------------------

struct DescentState {
    IUIAutomationCacheRequest* cache = nullptr;
    IUIAutomationCondition* all = nullptr;
    POINT pt{};
    std::chrono::steady_clock::time_point deadline;
    int calls = 0;
    std::vector<ElementRect> path;
    std::vector<ElementRect> best;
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
        Descend(hits[i].el.p, st);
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

// Parent walk from an element already known to sit at the point up to the target window
// (one cross-process call per level, cached bounds / kind / offscreen / native handle).
// Succeeds (possibly with an empty descendant list, when the point is on the window
// itself) only when the walk reaches the target window.
std::optional<std::vector<ElementRect>> ChainFromElementToTarget(
    IUIAutomationTreeWalker* walker, IUIAutomationCacheRequest* cache,
    IUIAutomationElement* root, HWND target, POINT pt, IUIAutomationElement* start,
    std::chrono::steady_clock::time_point deadline) {
    if (!walker || !start) {
        return std::nullopt;
    }
    ComPtr<IUIAutomationElement> cur;
    cur.p = start;
    cur->AddRef();
    const auto reversed = [](std::vector<ElementRect> innerFirst) {
        std::reverse(innerFirst.begin(), innerFirst.end());
        return innerFirst;
    };
    SafeArrayHolder rootId;
    root->GetRuntimeId(&rootId.p);  // may stay null; the window-handle check still applies
    std::vector<ElementRect> innerFirst;
    for (int depth = 0; depth < kMaxDepth && std::chrono::steady_clock::now() < deadline; ++depth) {
        SafeArrayHolder curId;
        if (SUCCEEDED(cur->GetRuntimeId(&curId.p)) && curId.p && RuntimeIdsEqual(rootId.p, curId.p)) {
            return reversed(std::move(innerFirst));  // the target window: stop below it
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
                return reversed(std::move(innerFirst));
            }
            return std::nullopt;  // another top-level window (the capture overlay)
        }
        if (!offscreen && RectArea(rc) > 0 && ::PtInRect(&rc, pt)) {
            innerFirst.push_back(ElementRect{rc, MapControlType(controlType)});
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
// overlay window and fails fast.
std::optional<std::vector<ElementRect>> QueryChainViaElementFromPoint(
    IUIAutomation* uia, IUIAutomationTreeWalker* walker, IUIAutomationCacheRequest* cache,
    IUIAutomationElement* root, HWND target, POINT pt,
    std::chrono::steady_clock::time_point deadline) {
    if (!walker) {
        return std::nullopt;
    }
    ComPtr<IUIAutomationElement> cur;
    if (FAILED(uia->ElementFromPointBuildCache(pt, cache, cur.put())) || !cur) {
        return std::nullopt;
    }
    return ChainFromElementToTarget(walker, cache, root, target, pt, cur.p, deadline);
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
std::vector<ElementRect> MsaaParentChain(const MsaaHit& hit, POINT pt,
                                         std::chrono::steady_clock::time_point deadline) {
    std::vector<ElementRect> innerFirst;
    if (!hit.inner) {
        return innerFirst;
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
    return innerFirst;
}

void ConsiderMsaaChain(std::optional<std::vector<ElementRect>>& best,
                       std::vector<ElementRect> cand) {
    if (cand.empty()) {
        return;
    }
    if (!best) {
        best = std::move(cand);
        return;
    }
    const long long candArea = RectArea(cand.back().rect);
    const long long bestArea = RectArea(best->back().rect);
    if (candArea < bestArea || (candArea == bestArea && cand.size() > best->size())) {
        best = std::move(cand);
    }
}

// Anchored hit test at the deepest Win32 child of the target under the point, then at the
// target itself. Each hit is converted to UIA and walked to the target; a conversion the
// provider refuses falls back to that hit's MSAA parent chain. The best candidate (smallest
// innermost rectangle, then deepest) wins across anchors.
std::optional<std::vector<ElementRect>> QueryChainViaMsaa(
    IUIAutomation* uia, IUIAutomationTreeWalker* walker, IUIAutomationCacheRequest* cache,
    IUIAutomationElement* root, HWND target, POINT pt,
    std::chrono::steady_clock::time_point deadline) {
    std::optional<std::vector<ElementRect>> best;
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
                if (!chain->empty()) {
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

std::vector<ElementRect> QueryUiaChain(IUIAutomation* uia, IUIAutomationCacheRequest* cache,
                                IUIAutomationCondition* all, IUIAutomationTreeWalker* walker,
                                HWND target, POINT pt,
                                std::chrono::steady_clock::time_point deadline) {
    ComPtr<IUIAutomationElement> root;
    if (FAILED(uia->ElementFromHandle(target, root.put())) || !root) {
        return {};
    }
    if (auto viaPoint = QueryChainViaElementFromPoint(uia, walker, cache, root.p, target, pt, deadline)) {
        return std::move(*viaPoint);
    }
    // Under a covering window (the capture overlay) ElementFromPoint always fails above.
    // The anchored MSAA hit test finds the innermost element inside the target regardless
    // of z-order. A chain ending in a control is complete; a region-ending MSAA chain is
    // compared with the scoped descent below (the last fallback), which can reach deeper
    // leaves in trees whose MSAA view is coarse (measured: Edge page content, Explorer
    // tab bar), while the descent alone stays shallow in trees it cannot trigger or
    // afford to walk (measured: Explorer nav tree items via MSAA, Win32 dialogs).
    auto viaMsaa = QueryChainViaMsaa(uia, walker, cache, root.p, target, pt, deadline);
    if (viaMsaa && !viaMsaa->empty() && IsControlElementKind(viaMsaa->back().kind)) {
        return std::move(*viaMsaa);
    }
    DescentState st;
    st.cache = cache;
    st.all = all;
    st.pt = pt;
    st.deadline = deadline;
    Descend(root.p, st);
    if (viaMsaa && !viaMsaa->empty()) {
        // The descent wins when it reached a strictly smaller leaf (raw depth alone is
        // misleading: MSAA parent chains carry window/client duplicate pairs).
        const long long msaaLeafArea = RectArea(viaMsaa->back().rect);
        if (!st.best.empty()) {
            const long long descentLeafArea = RectArea(st.best.back().rect);
            if (descentLeafArea < msaaLeafArea ||
                (descentLeafArea == msaaLeafArea && st.best.size() > viaMsaa->size())) {
                return st.best;
            }
        }
        return std::move(*viaMsaa);
    }
    return st.best;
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
    for (;;) {
        WireRequest req;
        if (!ReadExact(in, &req, sizeof(req)) || req.magic != kWireMagic) {
            break;  // parent closed the pipe (or is gone)
        }
        std::vector<ElementRect> elements;
        if (uia && cache && all) {
            elements = QueryUiaChain(uia.p, cache.p, all.p, walker ? walker.p : nullptr,
                                     reinterpret_cast<HWND>(static_cast<uintptr_t>(req.hwnd)),
                                     POINT{req.x, req.y}, std::chrono::steady_clock::now() + kQueryBudget);
        }
        if (elements.size() > kMaxWireRects) {
            elements.resize(kMaxWireRects);
        }
        std::vector<WireElement> wire(elements.size());
        for (size_t i = 0; i < elements.size(); ++i) {
            wire[i].rc = elements[i].rect;
            wire[i].kind = static_cast<int32_t>(elements[i].kind);
        }
        const uint32_t count = static_cast<uint32_t>(wire.size());
        if (!WriteExact(out, &count, sizeof(count)) ||
            (count > 0 && !WriteExact(out, wire.data(), static_cast<DWORD>(count * sizeof(WireElement))))) {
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
    if (!::CreatePipe(&outRead, &outWrite, &sa, 0)) {
        ::CloseHandle(inRead);
        ::CloseHandle(inWrite);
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
    std::optional<std::pair<HWND, POINT>> pending;
    std::optional<ElementProbeResult> result;
    std::atomic<bool> stop{false};
    bool done = false;
    HWND notify = nullptr;
    UINT resultMsg = 0;
};

namespace {

// Waits until `size` bytes can be read without blocking (false on timeout, stop or a dead child).
bool WaitForBytes(HelperSession& s, ElementProbe::State& st, DWORD size, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        DWORD avail = 0;
        if (!::PeekNamedPipe(s.fromChild, nullptr, 0, nullptr, &avail, nullptr)) {
            return false;
        }
        if (avail >= size) {
            return true;
        }
        if (st.stop.load() || std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        ::Sleep(1);
    }
}

// One round trip; nullopt when the helper failed (it is closed by the caller).
std::optional<std::vector<ElementRect>> AskHelper(HelperSession& s, ElementProbe::State& st, HWND hwnd, POINT pt) {
    WireRequest req;
    req.hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd));
    req.x = pt.x;
    req.y = pt.y;
    if (!WriteExact(s.toChild, &req, sizeof(req))) {
        return std::nullopt;
    }
    const auto timeout = s.firstReplyDone ? kReplyTimeout : kFirstReplyTimeout;
    uint32_t count = 0;
    if (!WaitForBytes(s, st, sizeof(count), timeout) || !ReadExact(s.fromChild, &count, sizeof(count)) ||
        count > kMaxWireRects) {
        return std::nullopt;
    }
    std::vector<WireElement> wire(count);
    if (count > 0 &&
        (!WaitForBytes(s, st, static_cast<DWORD>(count * sizeof(WireElement)), kReplyTimeout) ||
         !ReadExact(s.fromChild, wire.data(), static_cast<DWORD>(count * sizeof(WireElement))))) {
        return std::nullopt;
    }
    s.firstReplyDone = true;
    std::vector<ElementRect> elements;
    elements.reserve(count);
    for (const WireElement& w : wire) {
        elements.push_back(ElementRect{w.rc, KindFromWire(w.kind)});
    }
    return elements;
}

void WorkerMain(std::shared_ptr<ElementProbe::State> st) {
    HelperSession session;
    bool helperTried = false;

    for (;;) {
        HWND hwnd = nullptr;
        POINT pt{};
        {
            std::unique_lock<std::mutex> lock(st->mutex);
            st->cv.wait(lock, [&] { return st->stop.load() || st->pending.has_value(); });
            if (st->stop.load()) {
                break;
            }
            hwnd = st->pending->first;
            pt = st->pending->second;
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
            if (auto elements = AskHelper(session, *st, hwnd, pt)) {
                res.elements = std::move(*elements);
            } else {
                session.Close();  // hung, crashed or unreadable: Win32 children only from now on
            }
        }
        if (st->stop.load()) {
            break;
        }
        if (res.elements.empty()) {
            res.elements = QueryWin32ChildChain(hwnd, pt);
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

void ElementProbe::Request(HWND targetWindow, POINT screenPt) {
    if (!state_ || !targetWindow) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->stop.load()) {
            return;
        }
        state_->pending = std::make_pair(targetWindow, screenPt);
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
