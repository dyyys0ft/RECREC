#pragma once

#include <functional>
#include <string>

namespace recrec
{
    struct CloudflareSetupResult
    {
        bool ok = false;
        std::wstring error;
        std::wstring accountId;
        std::wstring bucket;
        std::wstring project;
        std::wstring publicBase;
        std::wstring endpoint;
        std::wstring accessKey;
        std::wstring secretKey;
        std::wstring adminPassword;
    };

    using CloudflareProgress = std::function<void(std::wstring const&)>;

    // Opens the Cloudflare token form with the permissions RECREC needs.
    std::wstring CloudflareTokenTemplateUrl();

    // Blocking: call from a worker thread. Creates the R2 bucket, the Pages
    // admin site, the R2 binding and _admin/auth.json, then verifies /admin.
    CloudflareSetupResult RunCloudflareSetup(std::wstring const& apiToken,
        CloudflareProgress const& progress);
}