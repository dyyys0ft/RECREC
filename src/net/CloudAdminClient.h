#pragma once

#include "app/UploadHistory.h"

#include <string>
#include <vector>

namespace recrec
{
    // Reads the authenticated video list from the admin panel. This uses the
    // admin password (not the R2 S3 keys), so it still works when the upload
    // credentials are temporarily broken.
    bool FetchCloudVideos(std::wstring const& publicBase,
        std::wstring const& adminPassword,
        std::vector<CloudVideoInfo>& videos,
        std::wstring& error);
}