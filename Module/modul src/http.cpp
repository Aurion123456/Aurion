#include "http.hpp"

#include "gzip.hpp"

#include <chrono>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace
{
struct PooledHttpClient
{
    std::unique_ptr<httplib::Client> client;
    std::chrono::steady_clock::time_point lastUsed;
};

std::mutex g_HttpPoolMutex;
std::unordered_map<std::string, std::vector<PooledHttpClient>> g_HttpClientPool;
constexpr size_t kMaxPooledClientsPerHost = 128;
constexpr auto kMaxPooledClientIdle = std::chrono::seconds(30);

std::unique_ptr<httplib::Client> AcquireHttpClient(const std::string& scheme_host, bool isHttps, bool& reused)
{
    {
        std::lock_guard<std::mutex> lock(g_HttpPoolMutex);
        auto it = g_HttpClientPool.find(scheme_host);
        if (it != g_HttpClientPool.end())
        {
            const auto now = std::chrono::steady_clock::now();
            while (!it->second.empty())
            {
                auto entry = std::move(it->second.back());
                it->second.pop_back();
                if (entry.client && entry.client->is_socket_open() && (now - entry.lastUsed) <= kMaxPooledClientIdle)
                {
                    reused = true;
                    return std::move(entry.client);
                }
            }
        }
    }

    reused = false;
    auto cli = std::make_unique<httplib::Client>(scheme_host);
    cli->set_address_family(AF_INET);
    cli->set_tcp_nodelay(true);
    cli->set_keep_alive(true);



    cli->set_follow_location(false);
    cli->set_connection_timeout(3, 0);
    cli->set_read_timeout(15, 0);
    cli->set_write_timeout(15, 0);
    cli->set_decompress(false);
    if (isHttps)
        cli->enable_server_certificate_verification(true);
    return cli;
}

void ReleaseHttpClient(const std::string& scheme_host, std::unique_ptr<httplib::Client> cli)
{
    if (!cli || !cli->is_socket_open())
        return;
    std::lock_guard<std::mutex> lock(g_HttpPoolMutex);
    auto& bucket = g_HttpClientPool[scheme_host];
    if (bucket.size() < kMaxPooledClientsPerHost)
        bucket.push_back({std::move(cli), std::chrono::steady_clock::now()});
}

bool HasCrlf(const std::string& value)
{
    return value.find('\r') != std::string::npos || value.find('\n') != std::string::npos;
}

bool IsLuarmorUrl(const std::string& url)
{
    const auto p = module::core::environment::c_http::parse_url(url);
    if (p.host.empty())
        return false;
    std::string host = p.host;
    std::transform(host.begin(), host.end(), host.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    constexpr std::string_view kDomain = "luarmor.net";
    constexpr std::string_view kSubdomain = ".luarmor.net";
    if (host == kDomain)
        return true;
    return host.size() > kSubdomain.size() &&
           host.compare(host.size() - kSubdomain.size(), kSubdomain.size(), kSubdomain) == 0;
}
}



int module::core::environment::c_http::funcnameinc = 0;

bool module::core::environment::c_http::is_url_blocked(const std::string& url)
{
    std::string lower = url;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    for (const auto& domain : blocked_domains)
        if (lower.find(domain) != std::string::npos)
            return true;
    return false;
}

std::string module::core::environment::c_http::get_hwid()
{
    static const std::string cached = []() -> std::string
    {
        HW_PROFILE_INFO hw_info{};
        std::string clean;

        if (GetCurrentHwProfile(&hw_info))
        {
            std::wstring w_guid(hw_info.szHwProfileGuid);
            for (wchar_t wc : w_guid)
            {
                if (wc != L'{' && wc != L'}' && wc != L'-')
                    clean += static_cast<char>(wc);
            }
        }

        if (clean.empty())
            clean = ("fallback");

        BCRYPT_ALG_HANDLE algorithm = nullptr;
        BCRYPT_HASH_HANDLE hash = nullptr;

        if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0)))
            return clean;

        DWORD hash_length = 0;
        DWORD obj_length = 0;
        DWORD bytes_done = 0;

        BCryptGetProperty(algorithm, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hash_length), sizeof(hash_length),
                          &bytes_done, 0);
        BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_length), sizeof(obj_length),
                          &bytes_done, 0);

        std::vector<uint8_t> hash_obj(obj_length);
        std::vector<uint8_t> digest(hash_length);

        if (!BCRYPT_SUCCESS(BCryptCreateHash(algorithm, &hash, hash_obj.data(), obj_length, nullptr, 0, 0)))
        {
            BCryptCloseAlgorithmProvider(algorithm, 0);
            return clean;
        }

        BCryptHashData(hash, reinterpret_cast<PUCHAR>(clean.data()), static_cast<ULONG>(clean.size()), 0);

        char computer_name[MAX_COMPUTERNAME_LENGTH + 1]{};
        DWORD name_len = sizeof(computer_name);
        if (GetComputerNameA(computer_name, &name_len))
            BCryptHashData(hash, reinterpret_cast<PUCHAR>(computer_name), name_len, 0);

        DWORD volume_serial = 0;
        if (GetVolumeInformationA(("C:\\"), nullptr, 0, &volume_serial, nullptr, nullptr, nullptr, 0))
            BCryptHashData(hash, reinterpret_cast<PUCHAR>(&volume_serial), sizeof(volume_serial), 0);

        BCryptFinishHash(hash, digest.data(), hash_length, 0);
        BCryptDestroyHash(hash);
        BCryptCloseAlgorithmProvider(algorithm, 0);

        std::string result(hash_length * 2, '\0');
        for (size_t i = 0; i < hash_length; i++)
            std::snprintf(&result[i * 2], 3, ("%02x"), digest[i]);

        return result;
    }();
    return cached;
}

module::core::environment::parsed_url_t module::core::environment::c_http::parse_url(const std::string& url)
{
    parsed_url_t p{};

    size_t scheme_end = url.find(("://"));
    if (scheme_end == std::string::npos)
        return p;

    p.scheme = url.substr(0, scheme_end);
    std::transform(p.scheme.begin(), p.scheme.end(), p.scheme.begin(), ::tolower);

    size_t host_start = scheme_end + 3;
    size_t auth_end = url.find_first_of("/?#", host_start);
    std::string authority = url.substr(host_start, auth_end == std::string::npos ? std::string::npos
                                                                                  : auth_end - host_start);
    if (auth_end == std::string::npos)
    {
        p.path = ("/");
    }
    else if (url[auth_end] == '/')
    {
        p.path = url.substr(auth_end);
    }
    else
    {
        p.path = ("/") + url.substr(auth_end);
    }

    const size_t at = authority.rfind('@');
    if (at != std::string::npos)
        authority = authority.substr(at + 1);
    if (authority.empty())
        return p;

    auto parse_port = [&](const std::string& portText, int& portOut) -> bool {
        if (portText.empty() || portText.size() > 5 ||
            portText.find_first_not_of("0123456789") != std::string::npos)
            return false;
        const int port = std::atoi(portText.c_str());
        if (port <= 0 || port > 65535)
            return false;
        portOut = port;
        return true;
    };

    if (authority[0] == '[')
    {
        const size_t close = authority.find(']');
        if (close == std::string::npos)
        {
            p.host.clear();
            return p;
        }
        p.host = authority.substr(0, close + 1);
        if (close + 1 == authority.size())
        {
            p.port = (p.scheme == ("https")) ? 443 : 80;
            return p;
        }
        if (authority[close + 1] != ':')
        {
            p.host.clear();
            return p;
        }
        if (!parse_port(authority.substr(close + 2), p.port))
        {
            p.host.clear();
            return p;
        }
        return p;
    }

    size_t colon = authority.find(':');
    if (colon != std::string::npos)
    {
        if (!parse_port(authority.substr(colon + 1), p.port))
        {
            p.host.clear();
            return p;
        }
        p.host = authority.substr(0, colon);
    }
    else
    {
        p.host = authority;
        p.port = (p.scheme == ("https")) ? 443 : 80;
    }
    if (p.host.empty())
        p.port = 0;

    return p;
}

static std::string NormalizeDotSegments(const std::string& path)
{
    std::vector<std::string> parts;
    size_t i = 0;
    while (i <= path.size())
    {
        size_t j = path.find('/', i);
        if (j == std::string::npos)
            j = path.size();
        const std::string seg = path.substr(i, j - i);
        if (seg == (".."))
        {
            if (!parts.empty())
                parts.pop_back();
        }
        else if (!seg.empty() && seg != ("."))
        {
            parts.push_back(seg);
        }
        if (j == path.size())
            break;
        i = j + 1;
    }
    std::string out = ("/");
    for (size_t k = 0; k < parts.size(); ++k)
    {
        if (k > 0)
            out += "/";
        out += parts[k];
    }
    const bool trailing = !path.empty() && path.back() == '/';
    const bool dot_end = path.size() >= 2 && path.compare(path.size() - 2, 2, ("/.")) == 0;
    const bool dotdot_end = path.size() >= 3 && path.compare(path.size() - 3, 3, ("/..")) == 0;
    if ((trailing || dot_end || dotdot_end) && out.back() != '/')
        out += "/";
    return out;
}

module::core::environment::http_result_t module::core::environment::c_http::do_request(request_method_t method,
                                                                                       const std::string& url,
                                                                                       const httplib::Headers& headers,
                                                                                       const std::string& body,
                                                                                       const std::string& content_type)
{
    http_result_t result{};

    const auto startTime = std::chrono::steady_clock::now();
    try
    {





        std::string currentUrl = url;
        request_method_t currentMethod = method;
        std::string currentBody = body;
        httplib::Headers reqHeaders = headers;
        for (int hop = 0; hop <= 5; ++hop)
        {
        parsed_url_t p = parse_url(currentUrl);
        if (p.host.empty())
        {
            result.error = ("invalid url");
            return result;
        }

        std::string scheme_host = p.scheme + ("://") + p.host + (":") + std::to_string(p.port);
        std::string ct = content_type.empty() ? ("application/octet-stream") : content_type;
        bool hasAcceptEncoding = false;
        for (const auto& h : reqHeaders)
        {
            if (_stricmp(h.first.c_str(), "Accept-Encoding") == 0)
            {
                hasAcceptEncoding = true;
                break;
            }
        }
        if (!hasAcceptEncoding)
            reqHeaders.insert({"Accept-Encoding", "gzip"});

        const bool isHttps = (p.scheme == ("https"));
        auto sendOnce = [&](httplib::Client& cli) -> httplib::Result
        {
            switch (currentMethod)
            {
            case H_GET:
                return cli.Get(p.path, reqHeaders);
            case H_HEAD:
                return cli.Head(p.path, reqHeaders);
            case H_POST:
                return cli.Post(p.path, reqHeaders, currentBody, ct.c_str());
            case H_PUT:
                return cli.Put(p.path, reqHeaders, currentBody, ct.c_str());
            case H_DELETE:
                return cli.Delete(p.path, reqHeaders, currentBody, ct.c_str());
            case H_OPTIONS:
                return cli.Options(p.path, reqHeaders);
            case H_PATCH:
                return cli.Patch(p.path, reqHeaders, currentBody, ct.c_str());
            default:
                return httplib::Result{};
            }
        };

        bool reused = false;
        auto cli = AcquireHttpClient(scheme_host, isHttps, reused);
        httplib::Result res = sendOnce(*cli);


        if (!res && reused)
        {
            cli.reset();
            bool freshReused = false;
            cli = AcquireHttpClient(scheme_host, isHttps, freshReused);
            res = sendOnce(*cli);
        }

        if (!res)
        {
            result.error = ("request failed: ") + httplib::to_string(res.error());
            return result;
        }

        result.success = true;
        result.status_code = res->status;
        result.body = res->body;
        result.headers = res->headers;

        ReleaseHttpClient(scheme_host, std::move(cli));

        const bool isRedirect = result.status_code == 301 || result.status_code == 302 || result.status_code == 303 ||
                                result.status_code == 307 || result.status_code == 308;
        if (!isRedirect)
            break;
        const std::string location = res->get_header_value("Location");
        if (location.empty())
            break;
        if (hop >= 5)
        {
            result.success = false;
            result.error = ("too many redirects");
            return result;
        }
        std::string nextUrl;
        if (_strnicmp(location.c_str(), ("http://"), 7) == 0 || _strnicmp(location.c_str(), ("https://"), 8) == 0)
            nextUrl = location;
        else if (location.rfind(("//"), 0) == 0)
            nextUrl = p.scheme + (":") + location;
        else if (!location.empty() && location[0] == '#')
            break;
        else if (!location.empty() && location[0] == '?')
        {
            const std::string basePath = p.path.substr(0, p.path.find_first_of("?#"));
            nextUrl = p.scheme + ("://") + p.host + (":") + std::to_string(p.port) + basePath + location;
        }
        else if (!location.empty() && location[0] == '/')
        {
            const size_t suffixPos = location.find_first_of("?#");
            const std::string locPath = suffixPos == std::string::npos ? location : location.substr(0, suffixPos);
            const std::string suffix = suffixPos == std::string::npos ? std::string() : location.substr(suffixPos);
            nextUrl = p.scheme + ("://") + p.host + (":") + std::to_string(p.port) +
                      NormalizeDotSegments(locPath) + suffix;
        }
        else
        {
            const std::string pathNoQuery = p.path.substr(0, p.path.find_first_of("?#"));
            const size_t slash = pathNoQuery.rfind('/');
            const std::string dir = slash == std::string::npos ? ("/") : pathNoQuery.substr(0, slash + 1);
            const size_t suffixPos = location.find_first_of("?#");
            const std::string locPath = suffixPos == std::string::npos ? location : location.substr(0, suffixPos);
            const std::string suffix = suffixPos == std::string::npos ? std::string() : location.substr(suffixPos);
            nextUrl = p.scheme + ("://") + p.host + (":") + std::to_string(p.port) +
                      NormalizeDotSegments(dir + locPath) + suffix;
        }
        if (is_url_blocked(nextUrl))
        {
            result.success = false;
            result.error = ("redirect to blocked url");
            return result;
        }
        parsed_url_t np = parse_url(nextUrl);
        if (np.host.empty() || (np.scheme != ("http") && np.scheme != ("https")))
        {
            result.success = false;
            result.error = ("invalid redirect url");
            return result;
        }
        const bool hostChanged = _stricmp(np.host.c_str(), p.host.c_str()) != 0;
        const bool portChanged = np.port != p.port;
        const bool downgraded = p.scheme == ("https") && np.scheme == ("http");
        if (hostChanged || portChanged || downgraded)
        {
            httplib::Headers filtered;
            for (const auto& h : reqHeaders)
            {
                std::string lname = h.first;
                std::transform(lname.begin(), lname.end(), lname.begin(), ::tolower);
                const bool sensitive = lname.rfind("roblox-session-id", 0) == 0 || lname == ("exploit-guid") ||
                                       lname == ("fingerprint") || lname.rfind("seliware-", 0) == 0 ||
                                       lname == ("cookie") || lname == ("authorization") ||
                                       lname.rfind("proxy-authorization", 0) == 0 ||
                                       lname.find("api-key") != std::string::npos ||
                                       lname.find("apikey") != std::string::npos ||
                                       lname.find("token") != std::string::npos ||
                                       lname.find("secret") != std::string::npos ||
                                       lname.find("password") != std::string::npos ||
                                       lname.find("session") != std::string::npos;
                if (sensitive)
                    continue;
                filtered.insert(h);
            }
            reqHeaders = std::move(filtered);
        }
        if (currentMethod != H_HEAD &&
            (result.status_code == 303 ||
             ((result.status_code == 301 || result.status_code == 302) && currentMethod == H_POST)))
        {
            currentMethod = H_GET;
            currentBody.clear();
        }
        currentUrl = std::move(nextUrl);
        }


        bool gzipEncoded = false;
        for (const auto& h : result.headers)
        {
            if (_stricmp(h.first.c_str(), "Content-Encoding") == 0 && h.second == "gzip")
            {
                gzipEncoded = true;
                break;
            }
        }
        if (gzipEncoded || Gzip::LooksGzipped(result.body))
        {
            std::string decoded;
            if (Gzip::Decompress(result.body, decoded))
                result.body = std::move(decoded);
        }
    }
    catch (const std::exception& ex)
    {
        result.error = std::string(("request failed: ")) + ex.what();
    }
    catch (...)
    {
        result.error = ("request failed: unknown exception");
    }

    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startTime).count();
    if (elapsedMs >= 80)
        LOG_TRACE("Perf", "HTTP %s took %lldms (status=%d)", url.c_str(), static_cast<long long>(elapsedMs),
                  result.status_code);

    return result;
}

std::string module::core::environment::c_http::get_status_phrase(int code)
{
    switch (code)
    {
    case 100:
        return ("Continue");
    case 101:
        return ("Switching Protocols");
    case 102:
        return ("Processing");
    case 103:
        return ("Early Hints");
    case 200:
        return ("OK");
    case 201:
        return ("Created");
    case 202:
        return ("Accepted");
    case 203:
        return ("Non-Authoritative Information");
    case 204:
        return ("No Content");
    case 205:
        return ("Reset Content");
    case 206:
        return ("Partial Content");
    case 207:
        return ("Multi-Status");
    case 208:
        return ("Already Reported");
    case 226:
        return ("IM Used");
    case 300:
        return ("Multiple Choices");
    case 301:
        return ("Moved Permanently");
    case 302:
        return ("Found");
    case 303:
        return ("See Other");
    case 304:
        return ("Not Modified");
    case 305:
        return ("Use Proxy");
    case 307:
        return ("Temporary Redirect");
    case 308:
        return ("Permanent Redirect");
    case 400:
        return ("Bad Request");
    case 401:
        return ("Unauthorized");
    case 402:
        return ("Payment Required");
    case 403:
        return ("Forbidden");
    case 404:
        return ("Not Found");
    case 405:
        return ("Method Not Allowed");
    case 406:
        return ("Not Acceptable");
    case 407:
        return ("Proxy Authentication Required");
    case 408:
        return ("Request Timeout");
    case 409:
        return ("Conflict");
    case 410:
        return ("Gone");
    case 411:
        return ("Length Required");
    case 412:
        return ("Precondition Failed");
    case 413:
        return ("Payload Too Large");
    case 414:
        return ("URI Too Long");
    case 415:
        return ("Unsupported Media Type");
    case 416:
        return ("Range Not Satisfiable");
    case 417:
        return ("Expectation Failed");
    case 418:
        return ("I'm a teapot");
    case 422:
        return ("Unprocessable Entity");
    case 423:
        return ("Locked");
    case 424:
        return ("Failed Dependency");
    case 426:
        return ("Upgrade Required");
    case 428:
        return ("Precondition Required");
    case 429:
        return ("Too Many Requests");
    case 431:
        return ("Request Header Fields Too Large");
    case 451:
        return ("Unavailable For Legal Reasons");
    case 500:
        return ("Internal Server Error");
    case 501:
        return ("Not Implemented");
    case 502:
        return ("Bad Gateway");
    case 503:
        return ("Service Unavailable");
    case 504:
        return ("Gateway Time-out");
    case 505:
        return ("HTTP Version Not Supported");
    case 506:
        return ("Variant Also Negotiates");
    case 507:
        return ("Insufficient Storage");
    case 508:
        return ("Loop Detected");
    case 510:
        return ("Not Extended");
    case 511:
        return ("Network Authentication Required");
    default:
        return std::string();
    }
}

static void read_game_ids(lua_State* L, std::string& job_id, std::string& place_id)
{
    lua_getglobal(L, ("game"));
    if (!lua_isnil(L, -1) && (lua_isuserdata(L, -1) || lua_istable(L, -1)))
    {
        lua_getfield(L, -1, ("JobId"));
        if (lua_isstring(L, -1))
            job_id = lua_tostring(L, -1);
        lua_pop(L, 1);

        if (job_id.empty())
        {
            lua_getfield(L, -1, ("GameId"));
            if (lua_isnumber(L, -1))
                job_id = std::to_string(static_cast<uint64_t>(lua_tonumber(L, -1)));
            else if (lua_isstring(L, -1))
                job_id = lua_tostring(L, -1);
            lua_pop(L, 1);
        }

        lua_getfield(L, -1, ("PlaceId"));
        if (lua_isnumber(L, -1))
            place_id = std::to_string(static_cast<uint64_t>(lua_tonumber(L, -1)));
        else if (lua_isstring(L, -1))
            place_id = lua_tostring(L, -1);
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
}



static std::mutex httpCacheMutex;
static std::unordered_map<std::string, std::string> httpCache;

static bool http_cache_lookup(const std::string& url, std::string& out)
{
    std::lock_guard<std::mutex> lock(httpCacheMutex);
    auto it = httpCache.find(url);
    if (it == httpCache.end())
        return false;

    out = it->second;
    return true;
}

static void http_cache_store(const std::string& url, const std::string& body)
{
    std::lock_guard<std::mutex> lock(httpCacheMutex);
    if (httpCache.size() > 64)
        httpCache.clear();

    httpCache[url] = body;
}

static char kHttpErrorMarker = 0;

void module::core::environment::c_http::check_http_error(lua_State* L, int)
{
    const int top = lua_gettop(L);
    if (top >= 2 && lua_islightuserdata(L, top - 1) && lua_touserdata(L, top - 1) == &kHttpErrorMarker)
    {
        const char* err = lua_tostring(L, top);
        luaL_error(L, ("%s"), err ? err : ("HttpGet failed"));
    }
}

int module::core::environment::c_http::http_get_cont(lua_State* L, int status)
{
    check_http_error(L, status);
    return lua_gettop(L) >= 1 ? 1 : 0;
}

inline int module::core::environment::c_http::http_get(lua_State* L)
{
    std::string url;

    if (!lua_isstring(L, 1))
    {
        luaL_checkstring(L, 2);
        url = lua_tostring(L, 2);
    }
    else
    {
        url = lua_tostring(L, 1);
    }

    const int urlIndex = lua_isstring(L, 1) ? 1 : 2;
    if (url.find(("http://")) != 0 && url.find(("https://")) != 0)
    {
        luaL_argerror(L, urlIndex, ("invalid protocol (expected 'http' or 'https')"));
        return 0;
    }

    if (is_url_blocked(url))
    {
        luaL_error(L, ("url is blocked"));
        return 0;
    }

    const bool noCache = lua_toboolean(L, urlIndex + 1) != 0;
    const bool isDebuncUrl = url.find(("debunc=")) != std::string::npos;
    const bool useCacheLookup = !noCache && (isDebuncUrl || lua_isboolean(L, urlIndex + 1));
    if (useCacheLookup)
    {
        std::string cached;
        if (http_cache_lookup(url, cached))
        {
            lua_pushlstring(L, cached.data(), cached.size());
            return 1;
        }
    }

    std::string game_id;
    std::string place_id;
    read_game_ids(L, game_id, place_id);

    using Json = nlohmann::json;
    httplib::Headers headers;
    Json session_id_json;

    session_id_json[("GameId")] = game_id;
    session_id_json[("PlaceId")] = place_id;

    const bool luarmorTarget = IsLuarmorUrl(url);
    headers.insert({("User-Agent"), ("Roblox/WinInet")});
    headers.insert({("Roblox-Session-Id"), session_id_json.dump()});
    headers.insert({("Roblox-Place-Id"), place_id});
    headers.insert({("Roblox-Game-Id"), game_id});
    headers.insert({("Exploit-Identifier"), luarmorTarget ? ("Seliware") : ModuleInfo::IdentifyExecutorName});


    if (luarmorTarget)
    {
        const std::string hwid = get_hwid();
        headers.insert({("Exploit-Guid"), hwid});
        headers.insert({("Fingerprint"), hwid});
        headers.insert({("Seliware-Fingerprint"), hwid});
        headers.insert({("Seliware-User-Identifier"), hwid});
    }
    headers.insert({("Accept"), ("*/*")});

    return Yielding::YieldExecution(
        L,
        [url, headers, noCache]() -> std::function<int(lua_State*)>
        {
            LOG_TRACE("HTTP", "GET started: url=%s", url.c_str());
            auto result = std::make_shared<http_result_t>(do_request(H_GET, url, headers, ""));
            LOG_TRACE("HTTP", "GET finished: url=%s status=%d bytes=%zu error=%s", url.c_str(), result->status_code,
                      result->body.size(), result->error.c_str());

            return [result, url, noCache](lua_State* L) -> int
            {



                if (!result->success)
                {
                    lua_pushlightuserdata(L, &kHttpErrorMarker);
                    lua_pushstring(L, result->error.empty() ? ("request failed") : result->error.c_str());
                    return 2;
                }

                if (result->status_code < 200 || result->status_code >= 300)
                {
                    lua_pushlightuserdata(L, &kHttpErrorMarker);
                    lua_pushfstring(L, ("HTTP %d"), result->status_code);
                    return 2;
                }

                if (!noCache)
                    http_cache_store(url, result->body);

                lua_pushlstring(L, result->body.data(), result->body.size());
                return 1;
            };
        });
}

inline int module::core::environment::c_http::request(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);

    lua_getfield(L, 1, ("Url"));
    if (!lua_isstring(L, -1))
        luaL_error(L, ("missing or invalid 'Url'"));

    std::string url = lua_tostring(L, -1);
    lua_pop(L, 1);

    if (url.find(("http://")) != 0 && url.find(("https://")) != 0)
    {
        luaL_error(L, ("invalid protocol (expected 'http' or 'https')"));
        return 0;
    }

    if (is_url_blocked(url))
    {
        luaL_error(L, ("url is blocked"));
        return 0;
    }

    auto method = H_GET;
    lua_getfield(L, 1, ("Method"));
    if (lua_isstring(L, -1))
    {
        std::string method_str = lua_tostring(L, -1);
        std::transform(method_str.begin(), method_str.end(), method_str.begin(), ::tolower);
        if (!request_method_map.count(method_str))
            luaL_error(L, ("invalid request method: '%s'"), method_str.c_str());

        method = request_method_map[method_str];
    }
    lua_pop(L, 1);

    httplib::Headers headers;
    lua_getfield(L, 1, ("Headers"));
    if (lua_istable(L, -1))
    {
        lua_pushnil(L);
        while (lua_next(L, -2))
        {
            if (!lua_isstring(L, -2) || !lua_isstring(L, -1))
                luaL_error(L, ("'Headers' must have string keys/values"));

            std::string key = lua_tostring(L, -2);
            std::string value = lua_tostring(L, -1);
            if (_stricmp(key.c_str(), ("Content-Length")) == 0)
                luaL_error(L, ("'Content-Length' cannot be overwritten"));
            if (HasCrlf(key) || HasCrlf(value))
                luaL_error(L, ("'Headers' must not contain CR or LF"));

            headers.insert({key, value});
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    std::string cookie_header;
    lua_getfield(L, 1, ("Cookies"));
    if (lua_istable(L, -1))
    {
        lua_pushnil(L);
        while (lua_next(L, -2))
        {
            if (!lua_isstring(L, -2) || !lua_isstring(L, -1))
                luaL_error(L, ("'Cookies' must have string keys/values"));

            const std::string cookie_key = lua_tostring(L, -2);
            const std::string cookie_value = lua_tostring(L, -1);
            if (HasCrlf(cookie_key) || HasCrlf(cookie_value))
                luaL_error(L, ("'Cookies' must not contain CR or LF"));

            if (!cookie_header.empty())
                cookie_header += ("; ");
            cookie_header += cookie_key;
            cookie_header += ("=");
            cookie_header += cookie_value;
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    if (!cookie_header.empty())
        headers.insert({("Cookie"), cookie_header});

    std::string body;
    lua_getfield(L, 1, ("Body"));
    if (lua_isstring(L, -1))
    {
        if (method == H_GET || method == H_HEAD)
            luaL_error(L, ("'Body' is not allowed for GET/HEAD requests"));

        size_t body_len = 0;
        const char* body_ptr = lua_tolstring(L, -1, &body_len);
        if (body_ptr)
            body.assign(body_ptr, body_len);
    }
    lua_pop(L, 1);

    std::string game_id;
    std::string place_id;
    read_game_ids(L, game_id, place_id);

    nlohmann::json session_id_json;
    session_id_json[("GameId")] = game_id;
    session_id_json[("PlaceId")] = place_id;

    auto has_header = [&](const std::string& key) -> bool
    {
        for (auto& h : headers)
            if (_stricmp(h.first.c_str(), key.c_str()) == 0)
                return true;
        return false;
    };

    const bool luarmorTarget = IsLuarmorUrl(url);
    if (!has_header(("User-Agent")))
        headers.insert({("User-Agent"), luarmorTarget ? ("Seliware/1.0") : ModuleInfo::ExecutorUserAgent});
    if (!has_header(("Roblox-Session-Id")))
        headers.insert({("Roblox-Session-Id"), session_id_json.dump()});
    if (!has_header(("Roblox-Place-Id")))
        headers.insert({("Roblox-Place-Id"), place_id});
    if (!has_header(("Roblox-Game-Id")))
        headers.insert({("Roblox-Game-Id"), game_id});
    if (!has_header(("Exploit-Identifier")))
        headers.insert({("Exploit-Identifier"), luarmorTarget ? ("Seliware") : ModuleInfo::IdentifyExecutorName});


    if (luarmorTarget)
    {
        const std::string hwid = get_hwid();
        if (!has_header(("Exploit-Guid")))
            headers.insert({("Exploit-Guid"), hwid});
        if (!has_header(("Fingerprint")))
            headers.insert({("Fingerprint"), hwid});
        if (!has_header(("Seliware-Fingerprint")))
            headers.insert({("Seliware-Fingerprint"), hwid});
        if (!has_header(("Seliware-User-Identifier")))
            headers.insert({("Seliware-User-Identifier"), hwid});
    }
    if (!has_header(("Accept")))
        headers.insert({("Accept"), ("*/*")});

    std::string content_type;
    for (auto it = headers.begin(); it != headers.end(); ++it)
    {
        if (_stricmp(it->first.c_str(), "Content-Type") == 0)
        {
            content_type = it->second;
            headers.erase(it);
            break;
        }
    }

    return Yielding::YieldExecution(
        L,
        [=]() -> std::function<int(lua_State*)>
        {
            LOG_TRACE("HTTP", "request started: method=%d url=%s", static_cast<int>(method), url.c_str());
            auto response = std::make_shared<http_result_t>(do_request(method, url, headers, body, content_type));
            LOG_TRACE("HTTP", "request finished: url=%s success=%d status=%d bytes=%zu error=%s", url.c_str(),
                      response->success ? 1 : 0, response->status_code, response->body.size(), response->error.c_str());

            return [response](lua_State* L) -> int
            {
                if (!response->success)
                {
                    lua_pushstring(L, (("request failed: ") + response->error).c_str());
                    return 1;
                }

                lua_newtable(L);
                lua_pushboolean(L, response->status_code >= 200 && response->status_code < 300);
                lua_setfield(L, -2, ("Success"));

                lua_pushinteger(L, response->status_code);
                lua_setfield(L, -2, ("StatusCode"));

                std::string phrase = get_status_phrase(response->status_code);
                lua_pushstring(L, phrase.c_str());
                lua_setfield(L, -2, ("StatusMessage"));

                lua_newtable(L);
                for (auto& header : response->headers)
                {
                    lua_pushstring(L, header.first.c_str());
                    lua_pushstring(L, header.second.c_str());
                    lua_settable(L, -3);
                }
                lua_setfield(L, -2, ("Headers"));

                lua_newtable(L);
                auto set_cookie_range = response->headers.equal_range(("Set-Cookie"));
                for (auto it = set_cookie_range.first; it != set_cookie_range.second; ++it)
                {
                    const std::string& cookie = it->second;
                    size_t eq = cookie.find('=');
                    size_t sc = cookie.find(';');
                    if (eq == std::string::npos)
                        continue;
                    std::string key = cookie.substr(0, eq);
                    std::string val = cookie.substr(eq + 1, (sc == std::string::npos ? cookie.size() : sc) - eq - 1);
                    lua_pushstring(L, key.c_str());
                    lua_pushstring(L, val.c_str());
                    lua_settable(L, -3);
                }
                lua_setfield(L, -2, ("Cookies"));

                lua_pushlstring(L, response->body.data(), response->body.size());
                lua_setfield(L, -2, ("Body"));

                return 1;
            };
        });
}

inline int module::core::environment::c_http::http_post(lua_State* L)
{
    std::string url;
    std::string body;
    std::string content_type = ("application/json");

    int arg_offset = 0;
    if (!lua_isstring(L, 1))
    {
        arg_offset = 1;
        luaL_checkstring(L, 2);
    }

    url = lua_tostring(L, 1 + arg_offset);

    if (lua_isstring(L, 2 + arg_offset))
    {
        size_t body_len = 0;
        const char* body_ptr = lua_tolstring(L, 2 + arg_offset, &body_len);
        if (body_ptr)
            body.assign(body_ptr, body_len);
    }

    if (lua_isstring(L, 3 + arg_offset))
        content_type = lua_tostring(L, 3 + arg_offset);
    else if (lua_isnumber(L, 3 + arg_offset))
    {
        int ct = static_cast<int>(lua_tointeger(L, 3 + arg_offset));
        switch (ct)
        {
        case 0:
            content_type = ("application/json");
            break;
        case 1:
            content_type = ("application/xml");
            break;
        case 2:
            content_type = ("application/x-www-form-urlencoded");
            break;
        case 3:
            content_type = ("text/plain");
            break;
        case 4:
            content_type = ("text/xml");
            break;
        default:
            content_type = ("application/json");
            break;
        }
    }

    if (url.find(("http://")) != 0 && url.find(("https://")) != 0)
    {
        luaL_argerror(L, 1 + arg_offset, ("invalid protocol (expected 'http' or 'https')"));
        return 0;
    }

    if (is_url_blocked(url))
    {
        luaL_error(L, ("url is blocked"));
        return 0;
    }

    std::string game_id;
    std::string place_id;
    read_game_ids(L, game_id, place_id);

    using Json = nlohmann::json;
    httplib::Headers headers;
    Json session_id_json;

    session_id_json[("GameId")] = game_id;
    session_id_json[("PlaceId")] = place_id;

    const bool luarmorTarget = IsLuarmorUrl(url);
    headers.insert({("User-Agent"), ("Roblox/WinInet")});
    headers.insert({("Roblox-Session-Id"), session_id_json.dump()});
    headers.insert({("Roblox-Place-Id"), place_id});
    headers.insert({("Roblox-Game-Id"), game_id});
    headers.insert({("Exploit-Identifier"), luarmorTarget ? ("Seliware") : ModuleInfo::IdentifyExecutorName});


    if (luarmorTarget)
    {
        const std::string hwid = get_hwid();
        headers.insert({("Exploit-Guid"), hwid});
        headers.insert({("Fingerprint"), hwid});
        headers.insert({("Seliware-Fingerprint"), hwid});
        headers.insert({("Seliware-User-Identifier"), hwid});
    }
    headers.insert({("Accept"), ("*/*")});

    return Yielding::YieldExecution(L,
                                    [url, body, headers, content_type]() -> std::function<int(lua_State*)>
                                    {
                                        auto result = std::make_shared<http_result_t>(
                                            do_request(H_POST, url, headers, body, content_type));

                                        return [result](lua_State* L) -> int
                                        {
                                            if (!result->success)
                                            {
                                                lua_pushstring(L, (("http_post failed: ") + result->error).c_str());
                                                return 1;
                                            }

                                            if (result->status_code < 200 || result->status_code >= 300)
                                            {
                                                std::stringstream err;
                                                err << ("http_post returned status: ") << result->status_code;
                                                lua_pushstring(L, err.str().c_str());
                                                return 1;
                                            }

                                            lua_pushlstring(L, result->body.data(), result->body.size());
                                            return 1;
                                        };
                                    });
}

void module::core::environment::c_http::register_lib(lua_State* L)
{
    funcnameinc = 0;

    lua_pushcclosurek(L, c_http::http_get, ("HttpGet"), 0, c_http::http_get_cont);
    Environment->TrackClosure(clvalue(index2addr(L, -1)));
    lua_setglobal(L, ("HttpGet"));
    Environment->make_global(L, ("HttpPost"), c_http::http_post, funcnameinc++);
    Environment->make_global(L, ("request"), c_http::request, funcnameinc++);

    Environment->make_aliases(
        L, c_http::http_get, funcnameinc++,
        {("httpget"), ("HttpGetAsync"), ("httpgetasync"), ("syn_httpget"), ("gethttp"), ("httpGet")});
    Environment->make_aliases(
        L, c_http::http_post, funcnameinc++,
        {("httppost"), ("HttpPostAsync"), ("httppostasync"), ("syn_httppost"), ("posthttp"), ("httpPost")});
    Environment->make_aliases(L, c_http::request, funcnameinc++,
                              {("http_request"), ("httprequest"), ("syn_request"), ("krnl_request"), ("webrequest")});

    lua_newtable(L);
    Environment->make_table_function(L, ("request"), c_http::request, funcnameinc++);
    Environment->make_table_function(L, ("Request"), c_http::request, funcnameinc++);
    Environment->make_table_function(L, ("http_request"), c_http::request, funcnameinc++);
    lua_setglobal(L, ("http"));
}
