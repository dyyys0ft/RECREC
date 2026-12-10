#include "app/CloudflareSetup.h"

#include "app/AdminAuth.h"
#include "app/Localization.h"
#include "net/R2Uploader.h"
#include "resource.h"

#include <windows.h>
#include <winhttp.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/base.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace winrt::Windows::Data::Json;

namespace recrec
{
    namespace
    {
        struct HttpResult
        {
            int status = 0;
            std::string body;
        };

        struct WinHttpCloser
        {
            void operator()(HINTERNET handle) const
            {
                if (handle)
                    WinHttpCloseHandle(handle);
            }
        };

        using WinHttpHandle = std::unique_ptr<void, WinHttpCloser>;

        std::wstring HttpErrorText(std::wstring const& prefix)
        {
            auto code = GetLastError();
            wchar_t* buffer = nullptr;
            auto size = FormatMessageW(
                FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                    FORMAT_MESSAGE_IGNORE_INSERTS,
                nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
            std::wstring message = prefix;
            if (size && buffer)
            {
                message += L": ";
                message.append(buffer, size);
                LocalFree(buffer);
            }
            return message;
        }

        std::string Narrow(std::wstring const& text)
        {
            if (text.empty())
                return {};
            auto size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
            if (size <= 0)
                return {};
            std::string out(static_cast<size_t>(size), '\0');
            WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                static_cast<int>(text.size()), out.data(), size, nullptr,
                nullptr);
            return out;
        }

        std::wstring Widen(std::string const& text)
        {
            if (text.empty())
                return {};
            auto size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                static_cast<int>(text.size()), nullptr, 0);
            if (size <= 0)
                return {};
            std::wstring out(static_cast<size_t>(size), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                static_cast<int>(text.size()), out.data(), size);
            return out;
        }

        std::wstring Trim(std::wstring text)
        {
            auto notSpace = [](wchar_t c)
            {
                return c != L' ' && c != L'\t' && c != L'\r' && c != L'\n';
            };
            while (!text.empty() && !notSpace(text.back()))
                text.pop_back();
            size_t start = 0;
            while (start < text.size() && !notSpace(text[start]))
                ++start;
            return text.substr(start);
        }

        bool HttpRequest(std::wstring const& method, std::wstring const& url,
            std::wstring const& token, std::string const& body,
            std::string const& contentType, HttpResult& result,
            std::wstring& error)
        {
            URL_COMPONENTS components{};
            components.dwStructSize = sizeof(components);
            components.dwSchemeLength = static_cast<DWORD>(-1);
            components.dwHostNameLength = static_cast<DWORD>(-1);
            components.dwUrlPathLength = static_cast<DWORD>(-1);
            components.dwExtraInfoLength = static_cast<DWORD>(-1);
            if (!WinHttpCrackUrl(url.c_str(), 0, 0, &components))
            {
                error = HttpErrorText(L"No se pudo interpretar la URL");
                return false;
            }

            std::wstring host(components.lpszHostName,
                components.dwHostNameLength);
            std::wstring path(components.lpszUrlPath,
                components.dwUrlPathLength);
            if (components.lpszExtraInfo && components.dwExtraInfoLength)
                path.append(components.lpszExtraInfo,
                    components.dwExtraInfoLength);
            if (path.empty())
                path = L"/";

            WinHttpHandle session(WinHttpOpen(L"recrec/1.0",
                WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                WINHTTP_NO_PROXY_BYPASS, 0));
            if (!session)
            {
                error = HttpErrorText(L"No se pudo iniciar WinHTTP");
                return false;
            }
            WinHttpSetTimeouts(session.get(), 15000, 15000, 60000, 60000);

            WinHttpHandle connection(WinHttpConnect(session.get(), host.c_str(),
                components.nPort, 0));
            if (!connection)
            {
                error = HttpErrorText(L"No se pudo conectar con Cloudflare");
                return false;
            }

            DWORD flags = components.nScheme == INTERNET_SCHEME_HTTPS
                ? WINHTTP_FLAG_SECURE : 0;
            WinHttpHandle request(WinHttpOpenRequest(connection.get(),
                method.c_str(), path.c_str(), nullptr, WINHTTP_NO_REFERER,
                WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
            if (!request)
            {
                error = HttpErrorText(L"No se pudo crear la petición");
                return false;
            }

            std::wstring headers =
                L"User-Agent: recrec/1.0\r\nAccept: application/json\r\n";
            if (!token.empty())
                headers += L"Authorization: Bearer " + token + L"\r\n";
            if (!contentType.empty())
                headers += L"Content-Type: " + Widen(contentType) + L"\r\n";

            void* bodyData = body.empty()
                ? WINHTTP_NO_REQUEST_DATA
                : const_cast<char*>(body.data());
            if (!WinHttpSendRequest(request.get(), headers.c_str(),
                    static_cast<DWORD>(-1), bodyData,
                    static_cast<DWORD>(body.size()),
                    static_cast<DWORD>(body.size()), 0))
            {
                error = HttpErrorText(L"No se pudo enviar la petición");
                return false;
            }

            if (!WinHttpReceiveResponse(request.get(), nullptr))
            {
                error = HttpErrorText(L"No se recibió respuesta");
                return false;
            }

            DWORD status = 0;
            DWORD statusSize = sizeof(status);
            if (!WinHttpQueryHeaders(request.get(),
                    WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                    WINHTTP_NO_HEADER_INDEX))
            {
                error = HttpErrorText(L"No se pudo leer el estado HTTP");
                return false;
            }
            result.status = static_cast<int>(status);

            for (;;)
            {
                DWORD available = 0;
                if (!WinHttpQueryDataAvailable(request.get(), &available) ||
                    available == 0)
                    break;
                std::string chunk(available, '\0');
                DWORD read = 0;
                if (!WinHttpReadData(request.get(), chunk.data(), available,
                        &read) || read == 0)
                    break;
                chunk.resize(read);
                result.body += chunk;
            }

            return true;
        }

        bool ParseJson(std::string const& body, JsonObject& object)
        {
            try
            {
                object = JsonObject::Parse(winrt::to_hstring(body));
                return true;
            }
            catch (...)
            {
                return false;
            }
        }

        std::wstring ApiError(JsonObject const& response, int status)
        {
            std::wstring message;
            if (response)
            {
                try
                {
                    if (response.HasKey(L"errors"))
                    {
                        auto errors = response.GetNamedArray(L"errors");
                        if (errors.Size() > 0)
                        {
                            auto first = errors.GetObjectAt(0);
                            if (first.HasKey(L"message"))
                                message = first.GetNamedString(
                                    L"message").c_str();
                        }
                    }
                }
                catch (...)
                {
                }
            }
            if (message.empty())
                message = L"HTTP " + std::to_wstring(status);
            return message;
        }

        bool ApiCall(std::wstring const& method, std::wstring const& path,
            std::wstring const& token, std::string const& body,
            JsonObject& response, std::wstring& error)
        {
            HttpResult http;
            auto url = L"https://api.cloudflare.com/client/v4" + path;
            if (!HttpRequest(method, url, token, body,
                    body.empty() ? std::string() : "application/json",
                    http, error))
                return false;

            if (!ParseJson(http.body, response))
            {
                error = L"Cloudflare devolvió una respuesta inesperada (HTTP " +
                    std::to_wstring(http.status) + L")";
                return false;
            }

            bool success = false;
            try
            {
                success = response.GetNamedBoolean(L"success", false);
            }
            catch (...)
            {
            }
            if (!success || http.status < 200 || http.status >= 300)
            {
                error = ApiError(response, http.status);
                return false;
            }
            return true;
        }

        std::string JsonText(JsonObject const& object)
        {
            return winrt::to_string(object.Stringify());
        }

        std::string LoadWorkerScript()
        {
            auto module = GetModuleHandleW(nullptr);
            auto resource = FindResourceW(module,
                MAKEINTRESOURCEW(IDR_ADMIN_WORKER), RT_RCDATA);
            if (!resource)
                return {};
            auto handle = LoadResource(module, resource);
            if (!handle)
                return {};
            auto data = static_cast<char const*>(LockResource(handle));
            auto size = SizeofResource(module, resource);
            if (!data || size == 0)
                return {};
            return std::string(data, size);
        }

        void AddMultipartPart(std::string& body, std::string const& boundary,
            std::string const& name, std::string const& value,
            std::string const& filename = {},
            std::string const& contentType = {})
        {
            body += "--" + boundary + "\r\n";
            body += "Content-Disposition: form-data; name=\"" + name + "\"";
            if (!filename.empty())
                body += "; filename=\"" + filename + "\"";
            body += "\r\n";
            if (!contentType.empty())
                body += "Content-Type: " + contentType + "\r\n";
            body += "\r\n";
            body += value;
            body += "\r\n";
        }

        bool WaitForDeployment(std::wstring const& token,
            std::wstring const& accountId, std::wstring const& project,
            std::wstring const& deploymentId,
            CloudflareProgress const& progress, std::wstring& error)
        {
            for (int attempt = 0; attempt < 90; ++attempt)
            {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                JsonObject response;
                if (!ApiCall(L"GET",
                        L"/accounts/" + accountId + L"/pages/projects/" +
                            project + L"/deployments/" + deploymentId,
                        token, "", response, error))
                    return false;
                auto result = response.GetNamedObject(L"result");
                auto stage = result.GetNamedObject(L"latest_stage");
                std::wstring status = stage.GetNamedString(L"status").c_str();
                if (status == L"success")
                    return true;
                if (status == L"failure")
                {
                    error = Tr(L"The admin site deployment failed",
                        L"El despliegue del panel falló");
                    return false;
                }
                if (attempt == 25 && progress)
                    progress(Tr(L"Still deploying the admin site...",
                        L"Aún desplegando el panel..."));
            }
            error = Tr(L"The admin site deployment timed out",
                L"El despliegue del panel tardó demasiado");
            return false;
        }

        bool WaitForSite(std::wstring const& url,
            CloudflareProgress const& progress, std::wstring& error)
        {
            int lastStatus = 0;
            for (int attempt = 0; attempt < 60; ++attempt)
            {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                HttpResult site;
                std::wstring siteError;
                if (HttpRequest(L"GET", url, L"", "", "", site, siteError))
                {
                    lastStatus = site.status;
                    if (site.status == 200)
                        return true;
                }
                if (attempt == 20 && progress)
                    progress(Tr(L"Waiting for the admin site...",
                        L"Esperando al panel..."));
            }
            error = Tr(L"The admin site did not respond (HTTP ",
                L"El panel no respondió (HTTP ") +
                std::to_wstring(lastStatus) + L").";
            return false;
        }
    }

    std::wstring CloudflareTokenTemplateUrl()
    {
        return L"https://dash.cloudflare.com/profile/api-tokens?permissionGroupKeys=%5B%7B%22key%22%3A%22workers_r2%22%2C%22type%22%3A%22edit%22%7D%2C%7B%22key%22%3A%22page%22%2C%22type%22%3A%22edit%22%7D%2C%7B%22key%22%3A%22account_settings%22%2C%22type%22%3A%22read%22%7D%5D&accountId=*&zoneId=all&name=RECREC";
    }

    CloudflareSetupResult RunCloudflareSetup(std::wstring const& apiToken,
        CloudflareProgress const& progress)
    {
        CloudflareSetupResult result;
        auto report = [&](std::wstring const& text)
        {
            if (progress)
                progress(text);
        };
        auto fail = [&](std::wstring message)
        {
            result.error = std::move(message);
            return result;
        };

        auto token = Trim(apiToken);
        if (token.empty())
            return fail(Tr(L"Paste a Cloudflare API token first.",
                L"Pega primero un token de API de Cloudflare."));

        try
        {
            report(Tr(L"Checking the Cloudflare token",
                L"Comprobando el token de Cloudflare"));
            JsonObject verifyResponse;
            std::wstring error;
            if (!ApiCall(L"GET", L"/user/tokens/verify", token, "",
                    verifyResponse, error))
                return fail(Tr(
                    L"Could not read the token ID. Create the token from the link in this dialog (user API token).",
                    L"No se pudo leer el ID del token. Crea el token desde el enlace de este diálogo (token de usuario)."));
            std::wstring tokenId = verifyResponse.GetNamedObject(L"result")
                .GetNamedString(L"id").c_str();
            if (tokenId.empty())
                return fail(Tr(L"The token has no id.",
                    L"El token no tiene ID."));
            auto secret = Sha256Hex(Narrow(token));
            if (secret.empty())
                return fail(Tr(L"Could not derive the R2 secret.",
                    L"No se pudo derivar la clave de R2."));

            JsonObject accountsResponse;
            if (!ApiCall(L"GET", L"/accounts", token, "", accountsResponse,
                    error))
                return fail(Tr(L"Cloudflare rejected the token: ",
                    L"Cloudflare rechazó el token: ") + error);

            auto accounts = accountsResponse.GetNamedArray(L"result");
            if (accounts.Size() == 0)
                return fail(Tr(L"The token cannot access any Cloudflare account.",
                    L"El token no puede acceder a ninguna cuenta de Cloudflare."));
            auto account = accounts.GetObjectAt(0);
            std::wstring accountId = account.GetNamedString(L"id").c_str();
            std::wstring accountName = account.GetNamedString(L"name").c_str();
            report(Tr(L"Using Cloudflare account: ", L"Usando la cuenta: ") +
                accountName);

            report(Tr(L"Creating the R2 bucket", L"Creando el bucket de R2"));
            auto suffix = Widen(RandomHex(3));
            if (suffix.empty())
                suffix = std::to_wstring(GetTickCount64());
            std::wstring bucket = std::wstring(L"recrec-") + suffix;
            JsonObject bucketBody;
            bucketBody.SetNamedValue(L"name",
                JsonValue::CreateStringValue(winrt::hstring(bucket)));
            JsonObject bucketResponse;
            if (!ApiCall(L"POST",
                    L"/accounts/" + accountId + L"/r2/buckets", token,
                    JsonText(bucketBody), bucketResponse, error))
                return fail(Tr(L"Could not create the R2 bucket: ",
                    L"No se pudo crear el bucket de R2: ") + error);

            report(Tr(L"Creating the admin site",
                L"Creando el panel de administración"));
            auto project = bucket;
            JsonObject projectBody;
            projectBody.SetNamedValue(L"name",
                JsonValue::CreateStringValue(winrt::hstring(project)));
            projectBody.SetNamedValue(L"production_branch",
                JsonValue::CreateStringValue(L"main"));
            JsonObject projectResponse;
            if (!ApiCall(L"POST",
                    L"/accounts/" + accountId + L"/pages/projects", token,
                    JsonText(projectBody), projectResponse, error))
                return fail(Tr(L"Could not create the Pages project: ",
                    L"No se pudo crear el proyecto de Pages: ") + error);
            auto projectResult = projectResponse.GetNamedObject(L"result");
            std::wstring subdomain = projectResult.GetNamedString(L"subdomain").c_str();
            if (subdomain.empty())
                subdomain = project + L".pages.dev";

            report(Tr(L"Connecting the admin site to storage",
                L"Conectando el panel con el almacenamiento"));
            JsonObject bucketBinding;
            bucketBinding.SetNamedValue(L"name",
                JsonValue::CreateStringValue(winrt::hstring(bucket)));
            JsonObject r2Buckets;
            r2Buckets.SetNamedValue(L"BUCKET", bucketBinding);
            JsonObject production;
            production.SetNamedValue(L"r2_buckets", r2Buckets);
            JsonObject preview;
            preview.SetNamedValue(L"r2_buckets", r2Buckets);
            JsonObject deploymentConfigs;
            deploymentConfigs.SetNamedValue(L"production", production);
            deploymentConfigs.SetNamedValue(L"preview", preview);
            JsonObject bindingBody;
            bindingBody.SetNamedValue(L"deployment_configs",
                deploymentConfigs);
            JsonObject bindingResponse;
            if (!ApiCall(L"PATCH",
                    L"/accounts/" + accountId + L"/pages/projects/" +
                        project,
                    token, JsonText(bindingBody), bindingResponse, error))
                return fail(Tr(L"Could not bind the bucket: ",
                    L"No se pudo conectar el bucket: ") + error);

            report(Tr(L"Deploying the admin panel",
                L"Desplegando el panel de administración"));
            auto worker = LoadWorkerScript();
            if (worker.empty())
                return fail(Tr(L"The admin panel code is missing from this build.",
                    L"Falta el código del panel en esta compilación."));
            auto boundary = "----recrec" + RandomHex(8);
            std::string multipart;
            AddMultipartPart(multipart, boundary, "_worker.js", worker,
                "_worker.js", "application/javascript");
            AddMultipartPart(multipart, boundary, "manifest", "{}");
            AddMultipartPart(multipart, boundary, "branch", "main");
            AddMultipartPart(multipart, boundary, "commit_dirty", "true");
            multipart += "--" + boundary + "--\r\n";

            HttpResult deployHttp;
            if (!HttpRequest(L"POST",
                    L"https://api.cloudflare.com/client/v4/accounts/" +
                        accountId + L"/pages/projects/" + project +
                        L"/deployments",
                    token, multipart,
                    "multipart/form-data; boundary=" + boundary, deployHttp,
                    error))
                return fail(Tr(L"Could not deploy the admin site: ",
                    L"No se pudo desplegar el panel: ") + error);

            JsonObject deployResponse;
            if (!ParseJson(deployHttp.body, deployResponse) ||
                !deployResponse.GetNamedBoolean(L"success", false))
                return fail(Tr(L"Cloudflare rejected the deployment: ",
                    L"Cloudflare rechazó el despliegue: ") +
                    ApiError(deployResponse, deployHttp.status));

            auto deployment = deployResponse.GetNamedObject(L"result");
            std::wstring deploymentId = deployment.GetNamedString(L"id").c_str();
            if (deploymentId.empty())
                return fail(Tr(L"Cloudflare did not return a deployment id.",
                    L"Cloudflare no devolvió un ID de despliegue."));
            if (!WaitForDeployment(token, accountId, project, deploymentId,
                    progress, error))
                return fail(error);

            auto auth = GenerateAdminAuth();
            if (!auth.ok)
                return fail(auth.error);

            CloudConfig config;
            config.endpoint = L"https://" + accountId +
                L".r2.cloudflarestorage.com";
            config.bucket = bucket;
            config.accessKey = tokenId;
            config.secretKey = Widen(secret);
            config.publicBase = L"https://" + subdomain;
            config.prefix = L"recrec";

            report(Tr(L"Creating the admin password",
                L"Creando la contraseña del panel"));
            std::wstring uploadError;
            if (!PutCloudObject(config, L"_admin/auth.json", auth.json,
                    "application/json", uploadError))
                return fail(Tr(L"Could not upload the admin password: ",
                    L"No se pudo subir la contraseña del panel: ") +
                    uploadError);

            report(Tr(L"Checking the admin site", L"Comprobando el panel"));
            if (!WaitForSite(config.publicBase + L"/admin", progress, error))
                return fail(error);

            result.ok = true;
            result.accountId = accountId;
            result.bucket = bucket;
            result.project = project;
            result.publicBase = config.publicBase;
            result.endpoint = config.endpoint;
            result.accessKey = config.accessKey;
            result.secretKey = config.secretKey;
            result.adminPassword = auth.password;
            return result;
        }
        catch (winrt::hresult_error const& e)
        {
            return fail(Tr(L"Cloudflare setup failed: ",
                L"La configuración de Cloudflare falló: ") +
                std::wstring(e.message().c_str()));
        }
        catch (std::exception const& e)
        {
            return fail(Tr(L"Cloudflare setup failed: ",
                L"La configuración de Cloudflare falló: ") +
                Widen(e.what()));
        }
        catch (...)
        {
            return fail(Tr(L"Cloudflare setup failed.",
                L"La configuración de Cloudflare falló."));
        }
    }
}