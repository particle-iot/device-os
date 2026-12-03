/**
  Copyright (c) 2015 Particle Industries, Inc.  All rights reserved.

  This library is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License as published by the Free Software Foundation, either
  version 3 of the License, or (at your option) any later version.

  This library is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, see <http://www.gnu.org/licenses/>.
  ******************************************************************************
 */


#pragma once

#include <cstddef>

#if PLATFORM_THREADING

#include <functional>
#include <mutex>
#include <thread>
#include <future>
#include <cstring>
#include <utility>
#include <atomic>

#include "concurrent_hal.h"
#include "hal_platform.h"
#include "service_debug.h"

/**
 * Configuratino data for an active object.
 */
struct ActiveObjectConfiguration
{
    /**
     * Function to call when there are no objects to process in the queue.
     */
    typedef std::function<void(void)> background_task_t;

    /**
     * The function to run when there is nothing else to do.
     */
    background_task_t background_task;

    /**
     * Thread stack size.
     */
    size_t stack_size;

    /**
     * Time to wait for a message in the queue. This governs how often the
     * background task is executed.
     */
    unsigned take_wait;

    /**
     * How long to wait to put items in the queue before giving up.
     */
    unsigned put_wait;

    /**
     * The message capacity of the queue.
     */
    uint16_t queue_size;

    /**
     * Thread priority.
     */
    os_thread_prio_t priority;

    /**
     * Thread name
     */
    char task_name[64];
    static constexpr const char DEFAULT_TASK_NAME[] = "active_object";

public:
    ActiveObjectConfiguration(background_task_t task, unsigned take_wait_, unsigned put_wait_, uint16_t queue_size_,
            size_t stack_size_ = OS_THREAD_STACK_SIZE_DEFAULT, os_thread_prio_t priority = OS_THREAD_PRIORITY_DEFAULT,
            const char* name = nullptr) :
            background_task(task),
            stack_size(stack_size_),
            take_wait(take_wait_),
            put_wait(put_wait_),
            queue_size(queue_size_),
            priority(priority) {
        strncpy(task_name, name ? name : DEFAULT_TASK_NAME, sizeof(task_name) - 1);
    }
};

/**
 * A message passed to an active object.
 */
class Message
{

public:
    Message() {}
    virtual void operator()()=0;
    virtual ~Message() {}
};

/**
 * Abstract task. Subclasses must define invoke() and task_complete()
 */
template <typename T, typename C>
class AbstractTask : public Message
{
protected:
    /**
     * The function to invoke to retrieve the future result.
     */
    std::function<T(void)> work;

public:
    inline AbstractTask(const std::function<T()>& fn_) : work(std::move(fn_)) {}

    void operator()() override {
        C* that = ((C*)this);
        that->invoke();
        that->task_complete();
    }

};

/**
 * An asynchronous task. Disposes itself when complete.
 */
template <typename T>
class AsyncTask : public AbstractTask<T, AsyncTask<T>>
{
    using super = AbstractTask<T,AsyncTask<T>>;

public:
    inline AsyncTask(const std::function<T()>& fn_) :  super(fn_) {}

    inline void task_complete()
    {
        delete this;
    }

    inline void invoke()
    {
        this->work();
    }

};

/**
 * Promises. these are used for synchronous tasks.
 */
template<typename T, typename C> class AbstractPromise : public AbstractTask<T,C>
{

    os_semaphore_t complete;

protected:
    using task = AbstractTask<T, C>;

    void wait_complete()
    {
        os_semaphore_take(complete, CONCURRENT_WAIT_FOREVER, false);
    }

public:

    AbstractPromise(const std::function<T()>& fn_) : task(fn_), complete(nullptr)
    {
        os_semaphore_create(&complete, 1, 0);
    }

    virtual ~AbstractPromise()
    {
        dispose();
    }

    inline void dispose()
    {
        if (complete)
        {
            os_semaphore_destroy(complete);
            complete = nullptr;
        }
    }

    inline void task_complete()
    {
        os_semaphore_give(complete, false);
    }

};

/**
 * A promise that executes a function and returns the function result as the future
 * value.
 */
template<typename T> class SystemPromise : public AbstractPromise<T, SystemPromise<T>>
{
    /**
     * The result retrieved from the function.
     * Only valid once {@code complete} is {@code true}
     */
    T result;

    using super = AbstractPromise<T, SystemPromise<T>>;
    friend typename super::task;

    void invoke()
    {
        this->result = this->work();
    }

public:

    SystemPromise(const std::function<T()>& fn_) : super(fn_) {}
    virtual ~SystemPromise() = default;

    /**
     * wait for the result
     */
    T get()
    {
        this->wait_complete();
        return result;
    }
};

/**
 * Specialization of SystemPromise that waits for execution of a function returning void.
 */
template<> class SystemPromise<void> : public AbstractPromise<void, SystemPromise<void>>
{
    using super = AbstractPromise<void, SystemPromise<void>>;
    friend typename super::task;

    inline void invoke()
    {
        this->work();
    }

public:

    SystemPromise(const std::function<void()>& fn_) : super(fn_) {}
    virtual ~SystemPromise() = default;

    void get()
    {
        this->wait_complete();
    }
};

namespace particle {

template<typename F>
class SyncTask : public Message
{
public:
    using Result = decltype(std::declval<F&>()());

    explicit SyncTask(F& fn) :
            fn_(fn),
            result_(),
            waiter_(os_thread_current(nullptr)),
            done_(false) {
    }

    SyncTask(const SyncTask&) = delete;
    SyncTask& operator=(const SyncTask&) = delete;

    void operator()() override {
        result_ = fn_();
        const os_thread_t waiter = waiter_;
        done_.store(true, std::memory_order_release);
        os_thread_notify(waiter, nullptr);
    }

    Result wait() {
        while (!done_.load(std::memory_order_acquire)) {
            os_thread_wait(CONCURRENT_WAIT_FOREVER, nullptr);
        }
        return result_;
    }

private:
    F& fn_;
    Result result_;
    const os_thread_t waiter_;
    std::atomic<bool> done_;
};

} // namespace particle


class ActiveObjectBase
{
public:
    using Item = Message*;

protected:

    ActiveObjectConfiguration configuration;

    /**
     * The thread that runs this active object.
     */
    os_thread_t _thread;

    std::mutex _start;

    volatile bool started;

    /**
     * The main run loop for an active object.
     */
    void run();

protected:


    // todo - concurrent queue should be a strategy so it's pluggable without requiring inheritance
    virtual bool take(Item& item)=0;
    virtual bool put(Item& item, bool dontBlock = false)=0;

    /**
     * Static thread entrypoint to run this active object loop.
     * @param obj
     */
    static void run_active_object(void* data);

    void start_thread();

public:

    ActiveObjectBase(const ActiveObjectConfiguration& config) :
            configuration(config),
            _thread(OS_THREAD_INVALID_HANDLE),
            started(false) {
    }

    bool process();

    bool isCurrentThread() {
        return os_thread_is_current(_thread);
    }

    void setCurrentThread() {
        _thread = os_thread_current(nullptr);
    }

    bool isStarted() {
        return started;
    }

    template<typename R> bool invoke_async(const std::function<R(void)>& work, bool dontBlock = false)
    {
        auto task = new AsyncTask<R>(work);
        if (!task) {
            return false;
        }
        Item message = task;
        if (!put(message, dontBlock)) {
            delete task;
            return false;
        }
        return true;
    }

    template<typename R> SystemPromise<R>* invoke_future(const std::function<R(void)>& work)
    {
        auto promise = new SystemPromise<R>(work);
        if (promise)
        {
			Item message = promise;
			if (!put(message))
			{
				delete promise;
				promise = nullptr;
			}
        }
        return promise;
    }

    bool invoke_sync(Message& task)
    {
        Item message = &task;
        return put(message);
    }

};

class ActiveObjectQueue : public ActiveObjectBase
{
protected:

    os_queue_t  queue;

    virtual bool take(Item& result)
    {
        return !os_queue_take(queue, &result, configuration.take_wait, nullptr);
    }

    virtual bool put(Item& item, bool dontBlock)
    {
        return !os_queue_put(queue, &item, dontBlock ? 0 : configuration.put_wait, nullptr);
    }

    void createQueue()
    {
        os_queue_create(&queue, sizeof(Item), configuration.queue_size, nullptr);
    }

public:

    ActiveObjectQueue(const ActiveObjectConfiguration& config) : ActiveObjectBase(config), queue(NULL) {}

    void start()
    {
        createQueue();
    }
};


/**
 * An active object that runs the message pump on the calling thread.
 */
class ActiveObjectCurrentThreadQueue : public ActiveObjectQueue
{
public:
    ActiveObjectCurrentThreadQueue(const ActiveObjectConfiguration& config) : ActiveObjectQueue(config) {}

    /**
     * Start the message pump on this thread. This method does not return.
     */
    void start()
    {
        createQueue();
        setCurrentThread();
        run();
    }

    bool process()
    {
        return ActiveObjectQueue::process();
    }
};


/**
 * An active object that runs the message pump on a new thread using a queue
 * for the message store.
 */
class ActiveObjectThreadQueue : public ActiveObjectQueue
{
public:

    ActiveObjectThreadQueue(const ActiveObjectConfiguration& config) : ActiveObjectQueue(config) {}

// FIXME: some other feature flag?
#if HAL_PLATFORM_SOCKET_IOCTL_NOTIFY
    virtual bool take(Item& result) override
    {
        // Consume the one-shot wake hint: can shorten one sleep, never extend
        system_tick_t wait = configuration.take_wait;
        if (next_wake_timeout != 0) {
            if (next_wake_timeout < wait) {
                wait = next_wake_timeout;
            }
            next_wake_timeout = 0;
        }
        auto r = os_thread_wait(wait, nullptr);
        if (!os_queue_take(queue, &result, 0, nullptr)) {
            return true;
        }
        return r;
    }

    virtual bool put(Item& item, bool dontBlock) override
    {
        bool r = ActiveObjectQueue::put(item, dontBlock);
        if (r && _thread != OS_THREAD_INVALID_HANDLE) {
            os_thread_notify(_thread, nullptr);
        }
        return r;
    }

    void notify()
    {
        if (_thread != OS_THREAD_INVALID_HANDLE) {
            os_thread_notify(_thread, nullptr);
        }
    }

    void nextWakeTimeout(system_tick_t ms)
    {
        SPARK_ASSERT(isCurrentThread());
        if (next_wake_timeout == 0 || ms < next_wake_timeout) {
            next_wake_timeout = ms;
        }
    }
#endif // HAL_PLATFORM_SOCKET_IOCTL_NOTIFY

    void start()
    {
        createQueue();
        start_thread();
    }
private:
#if HAL_PLATFORM_SOCKET_IOCTL_NOTIFY
    system_tick_t next_wake_timeout = 0;
#endif // HAL_PLATFORM_SOCKET_IOCTL_NOTIFY
};



#endif // PLATFORM_THREADING

/**
 * This class implements a queue of asynchronous calls that can be scheduled from an ISR and then
 * invoked from an event loop running in a regular thread.
 */
class ISRTaskQueue {
public:
    struct Task;
    typedef void(*TaskFunc)(Task*);

    struct Task {
        TaskFunc func;
        Task* next; // Next element in the queue
        Task* prev; // Previous element in the queue

        explicit Task(TaskFunc func = nullptr) :
                func(func),
                next(nullptr),
                prev(nullptr) {
        }

        virtual ~Task() = default;

        // Task objects are not copyable nor movable
        Task(const Task&) = delete;
        Task& operator=(const Task&) = delete;
    };

    ISRTaskQueue() :
            firstTask_(nullptr),
            lastTask_(nullptr) {
    }

    /**
     * Add a task object to the queue.
     *
     * Calling this method is a no-op if the task object is already in the queue.
     */
    void enqueue(Task* task);

    /**
     * Remove a task object from the queue.
     *
     * Calling this method is a no-op if the task object is not in the queue.
     */
    void remove(Task* task);

    /**
     * Process the next task in the queue.
     *
     * @return `true` if the task was processed, or `false` if the queue was empty.
     */
    bool process();

private:
    Task* volatile firstTask_;
    Task* lastTask_;
};
