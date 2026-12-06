#pragma once

// Unit-test stand-in for src/AsyncSet.hpp.
//
// Error.hpp includes AsyncSet.hpp only for the nvidia::async::Error codes it
// converts from.  The real header needs the com.nvidia.Async D-Bus bindings,
// which are not available in every build environment, and the GPIO protector
// does not use them.

namespace nvidia::async
{

enum class Error
{
    InternalFailure,
    UnsupportedRequest,
    Timeout,
    Other,
};

} // namespace nvidia::async
