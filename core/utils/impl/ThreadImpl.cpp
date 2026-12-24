//---------------------------------------------------------------------------
/*
        TVP2 ( T Visual Presenter 2 )  A script authoring tool
        Copyright (C) 2000 W.Dee <dee@kikyou.info> and contributors

        See details of license at "license.txt"
*/
//---------------------------------------------------------------------------
// Thread base class
//---------------------------------------------------------------------------
#define NOMINMAX

#include "tjsCommHead.h"

// #include <process.h>
#include <algorithm>

#include "ThreadIntf.h"
#include "ThreadImpl.h"
#include "MsgIntf.h"
#include "DebugIntf.h"

#include <dispatch/dispatch.h>
#include <exception>
#include <mutex>
#include <thread>

//---------------------------------------------------------------------------
// tTVPThread : a wrapper class for thread
//---------------------------------------------------------------------------
tTVPThread::tTVPThread(bool suspended) {
    Terminated = false;
    Suspended = suspended;

    try {
        Handle = std::thread([this] { StartProc(this); });
    } catch(const std::system_error &) {
        // 捕获线程创建失败异常
        TVPThrowInternalError;
    }
}

//---------------------------------------------------------------------------
tTVPThread::~tTVPThread() { WaitFor(); }

//---------------------------------------------------------------------------
void *tTVPThread::StartProc(void *arg) {
    auto *_this = (tTVPThread *)arg;
    if(_this->Suspended) {
        std::unique_lock lk(_this->_mutex);
        _this->_cond.wait(lk);
    }
    _this->Execute();
    TVPOnThreadExited();
    return nullptr;
}

//---------------------------------------------------------------------------
void tTVPThread::WaitFor() {
    if(Handle.joinable()) {
        Handle.join();
    }
}

//---------------------------------------------------------------------------
tTVPThreadPriority tTVPThread::GetPriority() {
    // TODO: impl
    return ttpNormal;
}

//---------------------------------------------------------------------------
void tTVPThread::SetPriority(tTVPThreadPriority pri) {
    // TODO: impl
}

//---------------------------------------------------------------------------
// void tTVPThread::Suspend()
// {
// 	SuspendThread(Handle);
// }
//---------------------------------------------------------------------------
void tTVPThread::Resume() {
    Suspended = false;
    _cond.notify_one();
    // while((tjs_int32)ResumeThread(Handle) > 1) ;
}
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// tTVPThreadEvent
//---------------------------------------------------------------------------
void tTVPThreadEvent::Set() {
    std::unique_lock lk(Mutex);
    Handle.notify_one();
}

//---------------------------------------------------------------------------
void tTVPThreadEvent::WaitFor(tjs_uint timeout) {
    // wait for event;
    // returns true if the event is set, otherwise (when timed out)
    // returns false.

    std::unique_lock lk(Mutex);
    if(timeout != 0) {
        Handle.wait_for(lk, std::chrono::milliseconds(timeout));
    } else {
        Handle.wait(lk);
    }
}
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
tjs_int TVPDrawThreadNum = 1;

//---------------------------------------------------------------------------
static tjs_int GetProcesserNum() {
    static tjs_int processor_num = 0;
    if(!processor_num) {
        processor_num = std::thread::hardware_concurrency();
        tjs_char tmp[34];
        TVPAddLog(ttstr(TJS_W("Detected CPU core(s): ")) +
                  TJS_tTVInt_to_str(processor_num, tmp));
    }
    return processor_num;
}

tjs_int TVPGetProcessorNum() { return GetProcesserNum(); }

//---------------------------------------------------------------------------
tjs_int TVPGetThreadNum() {
    tjs_int threadNum = TVPDrawThreadNum ? TVPDrawThreadNum : GetProcesserNum();
    threadNum = std::min(threadNum, TVPMaxThreadNum);
    return threadNum;
}

//---------------------------------------------------------------------------
void TVPExecThreadTask(int numThreads, TVP_THREAD_TASK_FUNC func) {
    if(numThreads == 1) {
        func(0);
        return;
    }
    // An exception must not leave a dispatch block.
    struct Context {
        TVP_THREAD_TASK_FUNC func;
        std::once_flag once;
        std::exception_ptr error;
    } context{ func };
    dispatch_apply_f(numThreads, DISPATCH_APPLY_AUTO, &context,
                     [](void *data, size_t i) {
                         auto &context = *static_cast<Context *>(data);
                         try {
                             context.func(static_cast<int>(i));
                         } catch(...) {
                             std::call_once(context.once, [&] {
                                 context.error = std::current_exception();
                             });
                         }
                     });
    if(context.error)
        std::rethrow_exception(context.error);
}
//---------------------------------------------------------------------------

std::vector<std::function<void()>> _OnThreadExitedEvents;

void TVPOnThreadExited() {
    for(const auto &ev : _OnThreadExitedEvents) {
        ev();
    }
}

void TVPAddOnThreadExitEvent(const std::function<void()> &ev) {
    _OnThreadExitedEvents.emplace_back(ev);
}
