#pragma once

#include <string>

namespace recrec
{
    // Auth file written to R2 as _admin/auth.json. The Worker reads it to
    // validate the admin password, so new users do not need to configure
    // Cloudflare secrets by hand.
    struct AdminAuthFile
    {
        bool ok = false;
        std::wstring password;  // plain text, kept in the local settings
        std::string json;       // { version, salt, hash, sessionSecret }
        std::wstring error;
    };

    AdminAuthFile GenerateAdminAuth();
}