#pragma once

#include "SPBasic.h"

namespace stroke {

template<class Suite>
class ScopedSuite {
public:
    ScopedSuite(SPBasicSuite* basic, const char* name, int version)
        : basic_(basic), name_(name), version_(version)
    {
        const void* suite = nullptr;
        if (basic_ && basic_->AcquireSuite(name_, version_, &suite) == 0) {
            suite_ = static_cast<const Suite*>(suite);
        }
    }

    ~ScopedSuite()
    {
        if (suite_) {
            basic_->ReleaseSuite(name_, version_);
        }
    }

    ScopedSuite(const ScopedSuite&) = delete;
    ScopedSuite& operator=(const ScopedSuite&) = delete;
    explicit operator bool() const { return suite_ != nullptr; }
    const Suite& operator*() const { return *suite_; }
    const Suite* operator->() const { return suite_; }

private:
    SPBasicSuite* basic_;
    const char* name_;
    int version_;
    const Suite* suite_ = nullptr;
};

}  // namespace stroke
