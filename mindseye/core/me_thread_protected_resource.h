#pragma once

#include <mutex>
#include <utility>

template <typename T, typename Mutex = std::recursive_mutex>
class ThreadProtectedResource
{
private:
    T data;
    mutable Mutex mtx;

public:
    template<typename... Args>
    ThreadProtectedResource(Args&&... args) : data(std::forward<Args>(args)...) {}

    class Accessor
    {
    private:
        T& data_ref;
        std::unique_lock<Mutex> lock;

    friend class ThreadProtectedResource;
        Accessor(T& d, Mutex& m) : data_ref(d), lock(m) {}
        Accessor(const T& d, Mutex& m) : data_ref(const_cast<T&>(d)), lock(m) {}

    public:
        T* operator->() { return &data_ref; }
        const T* operator->() const { return &data_ref; }
        T& operator*() { return data_ref; }
        const T& operator*() const { return data_ref; }
    };

    // The only way to access the member forces you to take the lock
    Accessor access()
    {
        return Accessor(data, mtx);
    }
    Accessor access() const
    {
        return Accessor(data, mtx);
    }
};
