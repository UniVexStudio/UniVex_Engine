// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "hash_sha256.h"

namespace AE::Online {

using Utilities::kSha256BlockBytes;
using Utilities::kSha256DigestBytes;
using Utilities::kSha256Rounds;
using Utilities::kSha256StateWords;
using Utilities::kSha256WordBytes;
using Utilities::Sha256;
using Utilities::Sha256Digest;
using Utilities::HashFileSha256;
using Utilities::ParseSha256Hex;
using Utilities::ToHex;

} // namespace AE::Online
