#include "app/AdminAuth.h"

#include <windows.h>
#include <bcrypt.h>

#include <string>
#include <vector>

namespace
{
    bool RandomBytes(unsigned char* data, size_t size)
    {
        return BCryptGenRandom(nullptr, data, static_cast<ULONG>(size),
            BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
    }

    std::string Hex(std::vector<unsigned char> const& bytes)
    {
        static char const digits[] = "0123456789abcdef";
        std::string out;
        out.reserve(bytes.size() * 2);
        for (auto byte : bytes)
        {
            out.push_back(digits[byte >> 4]);
            out.push_back(digits[byte & 0x0F]);
        }
        return out;
    }

    bool Sha256HexInto(std::string const& input, std::string& hex)
    {
        BCRYPT_ALG_HANDLE algorithm = nullptr;
        BCRYPT_HASH_HANDLE hash = nullptr;
        DWORD objectSize = 0;
        DWORD hashSize = 0;
        DWORD written = 0;
        bool ok = false;

        if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
                nullptr, 0) != 0)
            return false;

        if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
                reinterpret_cast<PUCHAR>(&objectSize), sizeof(objectSize),
                &written, 0) != 0 ||
            BCryptGetProperty(algorithm, BCRYPT_HASH_LENGTH,
                reinterpret_cast<PUCHAR>(&hashSize), sizeof(hashSize),
                &written, 0) != 0)
        {
            BCryptCloseAlgorithmProvider(algorithm, 0);
            return false;
        }

        std::vector<unsigned char> object(objectSize);
        std::vector<unsigned char> digest(hashSize);
        if (BCryptCreateHash(algorithm, &hash, object.data(), objectSize,
                nullptr, 0, 0) == 0)
        {
            auto inputBytes = reinterpret_cast<PUCHAR>(
                const_cast<char*>(input.data()));
            ok = BCryptHashData(hash, inputBytes,
                    static_cast<ULONG>(input.size()), 0) == 0 &&
                BCryptFinishHash(hash, digest.data(), hashSize, 0) == 0;
            BCryptDestroyHash(hash);
        }

        BCryptCloseAlgorithmProvider(algorithm, 0);
        if (ok)
            hex = Hex(digest);
        return ok;
    }
}

namespace recrec
{
    AdminAuthFile GenerateAdminAuth()
    {
        AdminAuthFile result;

        std::vector<unsigned char> saltBytes(16);
        std::vector<unsigned char> passwordBytes(16);
        std::vector<unsigned char> secretBytes(32);
        if (!RandomBytes(saltBytes.data(), saltBytes.size()) ||
            !RandomBytes(passwordBytes.data(), passwordBytes.size()) ||
            !RandomBytes(secretBytes.data(), secretBytes.size()))
        {
            result.error = L"No se pudo generar la contraseña";
            return result;
        }

        auto salt = Hex(saltBytes);
        auto passwordNarrow = "recrec-" + Hex(passwordBytes);
        auto secret = Hex(secretBytes);

        std::string hash;
        if (!Sha256HexInto(salt + passwordNarrow, hash))
        {
            result.error = L"No se pudo calcular el hash de la contraseña";
            return result;
        }

        result.password = std::wstring(passwordNarrow.begin(), passwordNarrow.end());
        result.json = "{\"version\":1,\"salt\":\"" + salt +
            "\",\"hash\":\"" + hash +
            "\",\"sessionSecret\":\"" + secret + "\"}";
        result.ok = true;
        return result;
    }

    std::string RandomHex(size_t bytes)
    {
        if (bytes == 0)
            return {};
        std::vector<unsigned char> data(bytes);
        if (!RandomBytes(data.data(), data.size()))
            return {};
        return Hex(data);
    }

    std::string Sha256Hex(std::string const& input)
    {
        std::string hex;
        if (!Sha256HexInto(input, hex))
            return {};
        return hex;
    }
}