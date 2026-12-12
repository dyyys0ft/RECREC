#pragma once

#include <string>
#include <vector>

namespace recrec
{
    // A video that already exists in Cloudflare. Used to reconcile the local
    // history without depending on the R2 S3 credentials.
    struct CloudVideoInfo
    {
        std::wstring key;
        std::wstring title;
        std::wstring url;
        long long size = 0;
        long long originalSize = 0;
    };

    struct UploadRecord
    {
        std::wstring path;
        std::wstring key;
        std::wstring url;
        std::wstring status; // local, pending, queued, uploading, uploaded,
                             // failed, missing
        std::wstring error;
        long long size = 0;
        long long updatedAt = 0;
        long long uploadedAt = 0;
        long long nextRetryAt = 0;
        int attempts = 0;
        bool transcribeAfterUpload = false;
    };

    // Persistent upload ledger stored next to settings.json. It tracks every
    // local recording and survives restarts, so a failed Cloudflare upload can
    // be retried later instead of being forgotten.
    class UploadHistory
    {
    public:
        static std::wstring FilePath();

        void Load();
        bool Save() const;

        std::vector<UploadRecord> const& Records() const { return m_records; }
        UploadRecord* Find(std::wstring const& path);
        UploadRecord& Upsert(std::wstring const& path);
        void ScanFolder(std::wstring const& root);

        // Marks local files as uploaded by matching the sanitized name in the
        // cloud key (or the size when metadata exists). Returns how many rows
        // changed.
        int ApplyCloudVideos(std::vector<CloudVideoInfo> const& videos);

        std::vector<std::wstring> DuePaths(long long now) const;
        int Count(std::wstring const& status) const;
        long long BytesForStatus(std::wstring const& status) const;
        bool HasPending() const;

    private:
        std::vector<UploadRecord> m_records;
    };
}