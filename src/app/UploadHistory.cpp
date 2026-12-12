#include "app/UploadHistory.h"
#include "util/Log.h"

#include <windows.h>
#include <shlobj.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/base.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace winrt::Windows::Data::Json;

namespace recrec
{
    namespace
    {
        std::wstring KnownFolder(REFKNOWNFOLDERID id)
        {
            PWSTR raw = nullptr;
            if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw)))
                return {};
            std::wstring result(raw);
            CoTaskMemFree(raw);
            return result;
        }

        std::string ReadFileUtf8(std::wstring const& path)
        {
            std::ifstream stream(std::filesystem::path(path), std::ios::binary);
            if (!stream)
                return {};
            std::ostringstream buffer;
            buffer << stream.rdbuf();
            auto text = buffer.str();
            if (text.size() >= 3 &&
                static_cast<unsigned char>(text[0]) == 0xEF &&
                static_cast<unsigned char>(text[1]) == 0xBB &&
                static_cast<unsigned char>(text[2]) == 0xBF)
                text.erase(0, 3);
            return text;
        }

        bool WriteFileUtf8(std::wstring const& path, std::string const& text)
        {
            std::error_code error;
            auto parent = std::filesystem::path(path).parent_path();
            std::filesystem::create_directories(parent, error);
            if (error)
                return false;

            auto temporary = path + L".tmp";
            {
                std::ofstream stream(std::filesystem::path(temporary),
                    std::ios::binary | std::ios::trunc);
                if (!stream)
                    return false;
                stream.write(text.data(), static_cast<std::streamsize>(text.size()));
                stream.flush();
                if (!stream)
                    return false;
            }

            std::filesystem::remove(std::filesystem::path(path), error);
            error.clear();
            std::filesystem::rename(std::filesystem::path(temporary),
                std::filesystem::path(path), error);
            if (error)
            {
                std::filesystem::copy_file(std::filesystem::path(temporary),
                    std::filesystem::path(path),
                    std::filesystem::copy_options::overwrite_existing, error);
                std::filesystem::remove(std::filesystem::path(temporary), error);
            }
            return !error;
        }

        bool SamePath(std::wstring const& left, std::wstring const& right)
        {
            return _wcsicmp(left.c_str(), right.c_str()) == 0;
        }

        std::wstring Lower(std::wstring text)
        {
            for (auto& c : text)
                c = static_cast<wchar_t>(std::towlower(c));
            return text;
        }

        bool IsDigits(std::wstring const& text)
        {
            if (text.empty())
                return false;
            for (auto c : text)
            {
                if (c < L'0' || c > L'9')
                    return false;
            }
            return true;
        }

        bool IsHexSuffix(std::wstring const& text)
        {
            if (text.size() != 6)
                return false;
            for (auto c : text)
            {
                if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f')))
                    return false;
            }
            return true;
        }

        std::wstring NormalizedStem(std::wstring const& name, bool cloud)
        {
            auto stem = std::filesystem::path(name).stem().wstring();
            if (cloud)
            {
                // BuildCloudObjectKey appends "-<6 hex chars>" to the sanitized
                // stem. Remove it before comparing with the local file name.
                auto dash = stem.find_last_of(L'-');
                if (dash != std::wstring::npos &&
                    IsHexSuffix(stem.substr(dash + 1)))
                    stem.erase(dash);
            }

            std::wstring out;
            for (auto c : Lower(stem))
            {
                if ((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9'))
                    out.push_back(c);
            }
            return out;
        }

        bool IsVideoFile(std::filesystem::path const& path)
        {
            auto extension = path.extension().wstring();
            return _wcsicmp(extension.c_str(), L".mp4") == 0;
        }

        long long FileSize(std::wstring const& path)
        {
            std::error_code error;
            auto size = std::filesystem::file_size(path, error);
            return error ? 0 : static_cast<long long>(size);
        }

        bool FileExists(std::wstring const& path)
        {
            std::error_code error;
            return !path.empty() &&
                std::filesystem::is_regular_file(path, error);
        }

        std::wstring JsonString(JsonObject const& object, wchar_t const* key)
        {
            try
            {
                if (object.HasKey(key) &&
                    object.GetNamedValue(key).ValueType() ==
                        JsonValueType::String)
                    return object.GetNamedString(key).c_str();
            }
            catch (...) { }
            return {};
        }

        long long JsonNumber(JsonObject const& object, wchar_t const* key)
        {
            try
            {
                if (object.HasKey(key) &&
                    object.GetNamedValue(key).ValueType() ==
                        JsonValueType::Number)
                    return static_cast<long long>(
                        object.GetNamedNumber(key));
            }
            catch (...) { }
            return 0;
        }

        void SetString(JsonObject& object, wchar_t const* key,
            std::wstring const& value)
        {
            object.SetNamedValue(key,
                JsonValue::CreateStringValue(winrt::hstring(value)));
        }

        void SetNumber(JsonObject& object, wchar_t const* key, double value)
        {
            object.SetNamedValue(key,
                JsonValue::CreateNumberValue(value));
        }

        bool IsPendingStatus(std::wstring const& status)
        {
            return status == L"pending" || status == L"queued" ||
                status == L"uploading";
        }
    }

    std::wstring UploadHistory::FilePath()
    {
        wchar_t overridePath[MAX_PATH * 2]{};
        auto overrideSize = GetEnvironmentVariableW(
            L"RECREC_UPLOAD_HISTORY_PATH", overridePath,
            static_cast<DWORD>(std::size(overridePath)));
        if (overrideSize > 0 && overrideSize < std::size(overridePath))
            return overridePath;

        auto local = KnownFolder(FOLDERID_LocalAppData);
        if (local.empty())
            local = L".";
        return local + L"\\Recrec\\uploads.json";
    }

    void UploadHistory::Load()
    {
        m_records.clear();
        auto text = ReadFileUtf8(FilePath());
        if (text.empty())
            return;

        try
        {
            auto root = JsonObject::Parse(winrt::to_hstring(text));
            if (!root.HasKey(L"records") ||
                root.GetNamedValue(L"records").ValueType() !=
                    JsonValueType::Array)
                return;
            auto records = root.GetNamedArray(L"records");
            for (uint32_t i = 0; i < records.Size(); ++i)
            {
                auto object = records.GetObjectAt(i);
                UploadRecord record;
                record.path = JsonString(object, L"path");
                if (record.path.empty())
                    continue;
                record.key = JsonString(object, L"key");
                record.url = JsonString(object, L"url");
                record.status = JsonString(object, L"status");
                record.error = JsonString(object, L"error");
                record.size = JsonNumber(object, L"size");
                record.updatedAt = JsonNumber(object, L"updatedAt");
                record.uploadedAt = JsonNumber(object, L"uploadedAt");
                record.nextRetryAt = JsonNumber(object, L"nextRetryAt");
                record.attempts = static_cast<int>(
                    JsonNumber(object, L"attempts"));
                try
                {
                    if (object.HasKey(L"transcribeAfterUpload") &&
                        object.GetNamedValue(L"transcribeAfterUpload").ValueType() ==
                            JsonValueType::Boolean)
                        record.transcribeAfterUpload =
                            object.GetNamedBoolean(L"transcribeAfterUpload");
                }
                catch (...) { }

                if (record.status.empty())
                    record.status = L"local";
                // A row left as uploading/queued belongs to an interrupted
                // session: it must be offered as a recovery task again.
                if (record.status == L"uploading" || record.status == L"queued")
                    record.status = L"pending";
                m_records.push_back(std::move(record));
            }
        }
        catch (...)
        {
            Log(L"Upload history: invalid file, starting empty");
            m_records.clear();
        }
    }

    bool UploadHistory::Save() const
    {
        try
        {
            JsonObject root;
            SetNumber(root, L"version", 1);
            JsonArray records;
            for (auto const& record : m_records)
            {
                JsonObject object;
                SetString(object, L"path", record.path);
                SetString(object, L"key", record.key);
                SetString(object, L"url", record.url);
                SetString(object, L"status", record.status);
                SetString(object, L"error", record.error);
                SetNumber(object, L"size",
                    static_cast<double>(record.size));
                SetNumber(object, L"updatedAt",
                    static_cast<double>(record.updatedAt));
                SetNumber(object, L"uploadedAt",
                    static_cast<double>(record.uploadedAt));
                SetNumber(object, L"nextRetryAt",
                    static_cast<double>(record.nextRetryAt));
                SetNumber(object, L"attempts", record.attempts);
                object.SetNamedValue(L"transcribeAfterUpload",
                    JsonValue::CreateBooleanValue(
                        record.transcribeAfterUpload));
                records.Append(object);
            }
            root.SetNamedValue(L"records", records);
            return WriteFileUtf8(FilePath(),
                winrt::to_string(root.Stringify()));
        }
        catch (...)
        {
            Log(L"Upload history: could not save");
            return false;
        }
    }

    UploadRecord* UploadHistory::Find(std::wstring const& path)
    {
        for (auto& record : m_records)
        {
            if (SamePath(record.path, path))
                return &record;
        }
        return nullptr;
    }

    UploadRecord& UploadHistory::Upsert(std::wstring const& path)
    {
        if (auto existing = Find(path))
        {
            existing->size = FileSize(path);
            existing->updatedAt = static_cast<long long>(std::time(nullptr));
            return *existing;
        }

        UploadRecord record;
        record.path = path;
        record.size = FileSize(path);
        record.updatedAt = static_cast<long long>(std::time(nullptr));
        record.status = L"local";
        m_records.push_back(std::move(record));
        return m_records.back();
    }

    void UploadHistory::ScanFolder(std::wstring const& root)
    {
        if (root.empty())
            return;

        std::error_code error;
        if (!std::filesystem::is_directory(root, error))
            return;

        auto now = static_cast<long long>(std::time(nullptr));
        std::vector<std::wstring> seen;
        std::filesystem::recursive_directory_iterator iterator(root,
            std::filesystem::directory_options::skip_permission_denied, error);
        for (auto const& entry : iterator)
        {
            if (!entry.is_regular_file(error) || !IsVideoFile(entry.path()))
                continue;

            auto path = entry.path().wstring();
            seen.push_back(path);
            if (auto existing = Find(path))
            {
                auto size = FileSize(path);
                if (existing->size != size)
                {
                    existing->size = size;
                    existing->updatedAt = now;
                }
                if (existing->status == L"missing")
                {
                    existing->status = L"local";
                    existing->updatedAt = now;
                }
                continue;
            }

            UploadRecord record;
            record.path = path;
            record.size = FileSize(path);
            record.updatedAt = now;
            record.status = L"local";
            m_records.push_back(std::move(record));
        }

        for (auto& record : m_records)
        {
            if (record.status == L"uploaded")
                continue;
            if (!FileExists(record.path))
            {
                if (record.status != L"missing")
                {
                    record.status = L"missing";
                    record.updatedAt = now;
                }
            }
        }
    }

    int UploadHistory::ApplyCloudVideos(
        std::vector<CloudVideoInfo> const& videos)
    {
        int changed = 0;
        auto now = static_cast<long long>(std::time(nullptr));
        for (auto& record : m_records)
        {
            if (record.status == L"uploaded")
                continue;

            auto localStem = NormalizedStem(record.path, false);
            CloudVideoInfo const* match = nullptr;
            for (auto const& video : videos)
            {
                auto cloudStem = NormalizedStem(video.key, true);
                if (!localStem.empty() && localStem == cloudStem)
                {
                    match = &video;
                    break;
                }
            }
            if (!match)
            {
                // Older uploads may not have metadata but their size still
                // identifies the file when the name was edited.
                for (auto const& video : videos)
                {
                    if (record.size > 0 &&
                        (video.originalSize == record.size ||
                         video.size == record.size))
                    {
                        match = &video;
                        break;
                    }
                }
            }
            if (!match)
                continue;

            record.status = L"uploaded";
            record.key = match->key;
            record.url = match->url;
            record.error.clear();
            record.nextRetryAt = 0;
            if (record.uploadedAt == 0)
                record.uploadedAt = now;
            record.updatedAt = now;
            ++changed;
        }
        return changed;
    }

    std::vector<std::wstring> UploadHistory::DuePaths(long long now) const
    {
        std::vector<std::wstring> paths;
        for (auto const& record : m_records)
        {
            if (record.status != L"pending" && record.status != L"failed")
                continue;
            if (record.nextRetryAt > now)
                continue;
            if (!FileExists(record.path))
                continue;
            paths.push_back(record.path);
        }
        return paths;
    }

    int UploadHistory::Count(std::wstring const& status) const
    {
        return static_cast<int>(std::count_if(m_records.begin(),
            m_records.end(), [&status](UploadRecord const& record)
        {
            return record.status == status;
        }));
    }

    long long UploadHistory::BytesForStatus(std::wstring const& status) const
    {
        long long bytes = 0;
        for (auto const& record : m_records)
        {
            if (record.status == status)
                bytes += record.size;
        }
        return bytes;
    }

    bool UploadHistory::HasPending() const
    {
        for (auto const& record : m_records)
        {
            if (IsPendingStatus(record.status) || record.status == L"failed")
                return true;
        }
        return false;
    }
}