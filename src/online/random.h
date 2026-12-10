#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace sos::online {

// False only when the system generator fails.
bool RandomBytes(void* out, size_t size);
std::string RandomHex(size_t bytes);

}  // namespace sos::online
