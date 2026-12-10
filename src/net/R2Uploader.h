#pragma once

#include <functional>
#include <string>

namespace recrec
{
    // Cloudflare R2 (or any S3-compatible endpoint) credentials.
    struct CloudConfig
    {
        std::wstring endpoint;    // https://<account>.r2.cloudflarestorage.com
        std::wstring bucket;
        std::wstring accessKey;
        std::wstring secretKey;
        std::wstring publicBase;  // https://pub-xxxx.r2.dev or a custom domain
        std::wstring prefix = L"recrec";
    };

    struct CloudUploadResult
    {
        bool ok = false;
        std::wstring url;
        std::wstring key;
        std::wstring error;
    };

    bool CloudConfigComplete(CloudConfig const& config);

    // Object key inside the bucket, e.g. recrec/2026/12/10/Display-1-9f3a2c.mp4
    std::wstring BuildCloudObjectKey(std::wstring const& prefix,
        std::wstring const& filePath);

    // Blocking upload (call from a worker thread). progress goes 0..1.
    CloudUploadResult UploadToCloud(CloudConfig const& config,
        std::wstring const& filePath,
        std::function<void(double)> const& progress);

    // Small private object (admin auth/state JSON).
    bool PutCloudObject(CloudConfig const& config, std::wstring const& key,
        std::string const& body, std::string const& contentType,
        std::wstring& error);
}
