#include "core/element_probe.h"

#include <objbase.h>
#include <ole2.h>
#include <oleauto.h>
#include <uiautomation.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

namespace pellic {

namespace {

constexpr int kMaxDepth = 40;
constexpr auto kQueryBudget = std::chrono::milliseconds(400);
constexpr auto kStopWait = std::chrono::milliseconds(300);

template <typename T>
struct ComPtr {
    T* p = nullptr;
    ComPtr() = default;
    explicit ComPtr(T* raw) : p(raw) {}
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

struct ProbeRequest {
    HWND hwnd = nullptr;
    POINT pt{};
};

}  // namespace

struct ElementProbe::State {
    std::mutex mutex;
    std::condition_variable cv;
    std::optional<ProbeRequest> pending;
    std::optional<ElementProbeResult> result;
    bool stop = false;
    bool running = false;
    bool done = false;  // worker function returned
    HWND notify = nullptr;
    UINT resultMsg = 0;
};

namespace {

// UI Automation descent from the target window to the smallest element containing pt.
std::vector<RECT> QueryUiaChain(IUIAutomation* uia, IUIAutomationCacheRequest* cache,
                                IUIAutomationCondition* all, HWND target, POINT pt,
                                std::chrono::steady_clock::time_point deadline) {
    std::vector<RECT> rects;
    ComPtr<IUIAutomationElement> cur;
    if (FAILED(uia->ElementFromHandle(target, cur.put())) || !cur) {
        return rects;
    }
    for (int depth = 0; depth < kMaxDepth && std::chrono::steady_clock::now() < deadline; ++depth) {
        ComPtr<IUIAutomationElementArray> kids;
        if (FAILED(cur->FindAllBuildCache(TreeScope_Children, all, cache, kids.put())) || !kids) {
            break;
        }
        int count = 0;
        kids->get_Length(&count);
        ComPtr<IUIAutomationElement> best;
        RECT bestRect{};
        long long bestArea = 0;
        for (int i = 0; i < count; ++i) {
            ComPtr<IUIAutomationElement> kid;
            if (FAILED(kids->GetElement(i, kid.put())) || !kid) {
                continue;
            }
            BOOL offscreen = FALSE;
            kid->get_CachedIsOffscreen(&offscreen);
            RECT rc{};
            if (offscreen || FAILED(kid->get_CachedBoundingRectangle(&rc)) || !::PtInRect(&rc, pt)) {
                continue;
            }
            const long long area = static_cast<long long>(rc.right - rc.left) * (rc.bottom - rc.top);
            if (area <= 0) {
                continue;
            }
            // Smallest containing sibling wins; on a tie the later (usually the front one) wins.
            if (!best || area <= bestArea) {
                best = std::move(kid);
                bestRect = rc;
                bestArea = area;
            }
        }
        if (!best) {
            break;
        }
        rects.push_back(bestRect);
        cur = std::move(best);
    }
    return rects;
}

}  // namespace

std::vector<RECT> QueryWin32ChildChain(HWND targetWindow, POINT screenPt) {
    std::vector<RECT> rects;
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
        rects.push_back(rc);
        parent = child;
    }
    return rects;
}

namespace {

void WorkerMain(std::shared_ptr<ElementProbe::State> st) {
    const bool comOk = SUCCEEDED(::CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    ComPtr<IUIAutomation> uia;
    ComPtr<IUIAutomationCacheRequest> cache;
    ComPtr<IUIAutomationCondition> all;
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
        }
    } else {
        uia.reset();
    }

    for (;;) {
        ProbeRequest req;
        {
            std::unique_lock<std::mutex> lock(st->mutex);
            st->cv.wait(lock, [&] { return st->stop || st->pending.has_value(); });
            if (st->stop) {
                break;
            }
            req = *st->pending;
            st->pending.reset();
        }

        ElementProbeResult res;
        res.hwnd = req.hwnd;
        res.point = req.pt;
        if (uia && cache && all) {
            res.rects = QueryUiaChain(uia.p, cache.p, all.p, req.hwnd, req.pt,
                                      std::chrono::steady_clock::now() + kQueryBudget);
        }
        if (res.rects.empty()) {
            res.rects = QueryWin32ChildChain(req.hwnd, req.pt);
        }

        HWND notify = nullptr;
        UINT msg = 0;
        {
            std::lock_guard<std::mutex> lock(st->mutex);
            if (st->stop) {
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

    // Release every UIA object before CoUninitialize so UIAutomationCore.dll can unload.
    all.reset();
    cache.reset();
    uia.reset();
    if (comOk) {
        ::CoUninitialize();
    }
    {
        std::lock_guard<std::mutex> lock(st->mutex);
        st->done = true;
        st->running = false;
    }
    st->cv.notify_all();
}

}  // namespace

ElementProbe::ElementProbe() = default;

ElementProbe::~ElementProbe() {
    Stop();
}

bool ElementProbe::Start(HWND notify, UINT resultMsg) {
    Stop();
    auto st = std::make_shared<State>();
    st->notify = notify;
    st->resultMsg = resultMsg;
    st->running = true;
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
        if (state_->stop) {
            return;
        }
        state_->pending = ProbeRequest{targetWindow, screenPt};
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
    st->stop = true;
    st->pending.reset();
    st->notify = nullptr;
    st->cv.notify_all();
    // Bounded wait: a hung cross-process call must not freeze the overlay. The detached worker
    // owns its State and finishes (and unloads UI Automation) on its own.
    st->cv.wait_for(lock, kStopWait, [&] { return st->done; });
}

bool ElementProbe::IsRunning() const noexcept {
    return state_ != nullptr;
}

}  // namespace pellic
