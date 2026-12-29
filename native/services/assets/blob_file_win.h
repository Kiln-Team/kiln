// SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
#include "blob_file.h"

namespace ka {

// Transfers ownership only on success. The caller has already checked the path, identity and bytes.
std::shared_ptr<const BlobFile> adopt_blob_file(HANDLE h, const BY_HANDLE_FILE_INFORMATION& opened,
                                                std::string name, bool boot, std::string* why);
}  // namespace ka
