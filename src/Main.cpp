#include "Base.hpp"

#ifdef _WIN32
	#include <winsock2.h>
	#include <windows.h>
	#include <ws2tcpip.h>
#else
	#include <arpa/inet.h>
	#include <fcntl.h>
	#include <netdb.h>
	#include <netinet/in.h>
	#include <sys/socket.h>
	#include <sys/types.h>
	#include <unistd.h>
#endif

namespace fastdl
{
#ifdef _WIN32
	using socket_t = SOCKET;
	static constexpr socket_t kInvalidSocket = INVALID_SOCKET;

	static void CloseSocket(socket_t sock)
	{
		if( sock != INVALID_SOCKET )
			closesocket(sock);
	}

	static void ShutdownSocket(socket_t sock)
	{
		if( sock != INVALID_SOCKET )
			shutdown(sock, SD_BOTH);
	}
#else
	using socket_t = int;
	static constexpr socket_t kInvalidSocket = -1;

	static void CloseSocket(socket_t sock)
	{
		if( sock >= 0 )
			close(sock);
	}

	static void ShutdownSocket(socket_t sock)
	{
		if( sock >= 0 )
			shutdown(sock, SHUT_RDWR);
	}
#endif

	struct FileEntry
	{
		std::string route;
		std::string diskPath;
		std::uintmax_t size = 0;
	};

	struct TreeNode
	{
		std::string name;
		std::string route;
		std::uintmax_t size = 0;
		bool isFile = false;
		std::map<std::string, TreeNode> children;
	};

	static std::atomic<bool> g_running { false };
	static std::thread g_serverThread;
	static std::mutex g_stateMutex;
	static socket_t g_listenSocket = kInvalidSocket;
	static int g_port = 0;
	static std::string g_homePath;
	static std::string g_basePath;
	static std::string g_fsGame;

	static std::string ToLower(std::string value)
	{
		for( char &ch : value )
			ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		return value;
	}

	static std::string Trim(std::string value)
	{
		auto isSpace = []( unsigned char ch )
		{
			return std::isspace(ch) != 0;
		};

		value.erase(value.begin(), std::find_if(value.begin(), value.end(), [&]( char ch )
		{
			return !isSpace(static_cast<unsigned char>(ch));
		}));

		value.erase(std::find_if(value.rbegin(), value.rend(), [&]( char ch )
		{
			return !isSpace(static_cast<unsigned char>(ch));
		}).base(), value.end());

		return value;
	}

	static std::string StripColorCodes(std::string value)
	{
		std::string out;
		out.reserve(value.size());

		for( std::size_t i = 0; i < value.size(); ++i )
		{
			if( value[i] == '^' && i + 1 < value.size() )
			{
				const unsigned char code = static_cast<unsigned char>(value[i + 1]);
				if( code >= '0' && code <= '9' )
				{
					++i;
					continue;
				}
			}

			out.push_back(value[i]);
		}

		return Trim(out);
	}

	static std::string NormalizeSlashes(std::string value)
	{
		for( char &ch : value )
		{
			if( ch == '\\' )
				ch = '/';
		}

		while( !value.empty() && value.front() == '/' )
			value.erase(value.begin());

		return value;
	}

	static std::string CollapsePath(std::string value)
	{
		std::vector<std::string> parts;
		std::string token;

		auto flushToken = [&]( void )
		{
			if( token.empty() || token == "." )
			{
				token.clear();
				return;
			}

			if( token == ".." )
			{
				if( !parts.empty() )
					parts.pop_back();
				token.clear();
				return;
			}

			parts.push_back(token);
			token.clear();
		};

		value.push_back('/');
		for( char ch : value )
		{
			if( ch == '/' )
				flushToken();
			else
				token.push_back(ch);
		}

		std::string result;
		for( std::size_t i = 0; i < parts.size(); ++i )
		{
			if( i > 0 )
				result.push_back('/');
			result += parts[i];
		}

		return result;
	}

	static std::string NormalizePath(std::string value)
	{
		return CollapsePath(NormalizeSlashes(std::move(value)));
	}

	static std::string ToSystemPath(std::string value)
	{
		for( char &ch : value )
		{
			if( ch == '/' )
				ch = '\\';
		}
		return value;
	}

	static std::string JoinPath(const std::string &left, const std::string &right)
	{
		if( left.empty() )
			return NormalizePath(right);
		if( right.empty() )
			return NormalizePath(left);
		return NormalizePath(left + "/" + right);
	}

	static std::vector<std::string> SplitRoute(const std::string &route)
	{
		std::vector<std::string> parts;
		std::string part;
		for( char ch : route )
		{
			if( ch == '/' )
			{
				if( !part.empty() )
				{
					parts.push_back(part);
					part.clear();
				}
			}
			else
			{
				part.push_back(ch);
			}
		}

		if( !part.empty() )
			parts.push_back(part);

		return parts;
	}

	static std::string UrlDecode(const std::string &value)
	{
		std::string out;
		out.reserve(value.size());

		for( std::size_t i = 0; i < value.size(); ++i )
		{
			const char ch = value[i];
			if( ch == '%' && i + 2 < value.size() )
			{
				const char hi = value[i + 1];
				const char lo = value[i + 2];
				if( std::isxdigit(static_cast<unsigned char>(hi)) && std::isxdigit(static_cast<unsigned char>(lo)) )
				{
					const auto hexToInt = []( char c ) -> int
					{
						if( c >= '0' && c <= '9' )
							return c - '0';
						if( c >= 'a' && c <= 'f' )
							return 10 + ( c - 'a' );
						return 10 + ( c - 'A' );
					};

					out.push_back(static_cast<char>(( hexToInt(hi) << 4 ) | hexToInt(lo)));
					i += 2;
					continue;
				}
			}

			if( ch == '+' )
				out.push_back(' ');
			else
				out.push_back(ch);
		}

		return out;
	}

	static std::string CvarString(const char *name)
	{
		char buffer[1024] = {};
		Plugin_Cvar_VariableStringBuffer(name, buffer, sizeof(buffer));
		return Trim(buffer);
	}

	static int QueryPort()
	{
		int port = Plugin_Cvar_VariableIntegerValue("query_port");
		if( port <= 0 || port > 65535 )
			port = 8080;
		return port;
	}

	static bool EndsWithInsensitive(const std::string &value, const char *suffix)
	{
		const std::size_t suffixLen = std::strlen(suffix);
		if( value.size() < suffixLen )
			return false;

		const std::size_t offset = value.size() - suffixLen;
		for( std::size_t i = 0; i < suffixLen; ++i )
		{
			const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(value[offset + i])));
			const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(suffix[i])));
			if( a != b )
				return false;
		}

		return true;
	}

	static bool IsAllowedExtension(const std::string &path)
	{
		return EndsWithInsensitive(path, ".iwd") || EndsWithInsensitive(path, ".ff");
	}

	static bool StartsWith(const std::string &value, const std::string &prefix)
	{
		return value.size() >= prefix.size() && value.compare(0, prefix.size(), prefix) == 0;
	}

	static bool IsRegularFile(const std::string &path)
	{
#ifdef _WIN32
		const DWORD attr = GetFileAttributesA(ToSystemPath(path).c_str());
		return attr != INVALID_FILE_ATTRIBUTES && ( attr & FILE_ATTRIBUTE_DIRECTORY ) == 0;
#else
		std::error_code ec;
		return fs::is_regular_file(fs::path(path), ec);
#endif
	}

	static std::string HtmlEscape(const std::string &value)
	{
		std::string out;
		out.reserve(value.size());
		for( char ch : value )
		{
			switch( ch )
			{
			case '&': out += "&amp;"; break;
			case '<': out += "&lt;"; break;
			case '>': out += "&gt;"; break;
			case '"': out += "&quot;"; break;
			default: out.push_back(ch); break;
			}
		}
		return out;
	}

	static bool SendAll(socket_t sock, const char *data, int length)
	{
		int sent = 0;
		while( sent < length )
		{
			const int result = static_cast<int>(send(sock, data + sent, length - sent, 0));
			if( result <= 0 )
				return false;
			sent += result;
		}
		return true;
	}

	static bool SendString(socket_t sock, const std::string &value)
	{
		return SendAll(sock, value.c_str(), static_cast<int>(value.size()));
	}

	static void ReadPaths()
	{
		g_homePath = CvarString("fs_homepath");
		g_basePath = CvarString("fs_basepath");
		g_fsGame = NormalizePath(CvarString("fs_game"));
	}

	static bool QueryModsEnabled()
	{
		return Plugin_Cvar_VariableIntegerValue("query_mods") != 0;
	}

	static std::string HomeRoot()
	{
		return NormalizePath(g_homePath);
	}

	static std::string BaseRoot()
	{
		return NormalizePath(g_basePath);
	}

	static std::string ModUrlName()
	{
		const std::string normalized = NormalizePath(g_fsGame);
		const std::string prefix = "mods/";
		if( StartsWith(normalized, prefix) )
			return normalized.substr(prefix.size());
		return normalized;
	}

	static std::vector<std::string> DiscoverModNames()
	{
		std::set<std::string> names;

#ifdef _WIN32
		auto scanRoot = [&]( const std::string &root )
		{
			if( root.empty() )
				return;

			const std::string search = ToSystemPath(JoinPath(root, "*"));
			WIN32_FIND_DATAA findData {};
			HANDLE hFind = FindFirstFileA(search.c_str(), &findData);
			if( hFind == INVALID_HANDLE_VALUE )
				return;

			do
			{
				const char *name = findData.cFileName;
				if( !name || !*name )
					continue;

				if( std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0 )
					continue;

				if( ( findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) == 0 )
					continue;

				names.insert(name);
			} while( FindNextFileA(hFind, &findData) );

			FindClose(hFind);
		};

		scanRoot(JoinPath(HomeRoot(), "mods"));
		if( BaseRoot() != HomeRoot() )
			scanRoot(JoinPath(BaseRoot(), "mods"));
#else
		auto scanRoot = [&]( const std::string &root )
		{
			if( root.empty() )
				return;

			const fs::path rootPath(root);
			std::error_code ec;
			if( !fs::exists(rootPath, ec) || !fs::is_directory(rootPath, ec) )
				return;

			const fs::directory_options opts = fs::directory_options::skip_permission_denied;
			for( const fs::directory_entry &entry : fs::directory_iterator(rootPath, opts, ec) )
			{
				if( ec )
					break;

				std::error_code statusEc;
				if( !entry.is_directory(statusEc) )
					continue;

				const std::string name = entry.path().filename().generic_string();
				if( !name.empty() )
					names.insert(name);
			}
		};

		scanRoot(JoinPath(HomeRoot(), "mods"));
		if( BaseRoot() != HomeRoot() )
			scanRoot(JoinPath(BaseRoot(), "mods"));
#endif

		return std::vector<std::string>(names.begin(), names.end());
	}

	static bool IsInsideRoot(const std::string &candidate, const std::string &root)
	{
		const std::string cand = NormalizePath(candidate);
		const std::string base = NormalizePath(root);

		if( base.empty() || cand.size() < base.size() )
			return false;

		if( cand.compare(0, base.size(), base) != 0 )
			return false;

		return cand.size() == base.size() || cand[base.size()] == '/';
	}

	static std::string ResolveExistingPath(const std::string &route)
	{
		const std::string normalized = NormalizePath(UrlDecode(route));
		if( normalized.empty() )
			return {};

		const std::string usermapsPrefix = "usermaps/";
		const bool queryMods = QueryModsEnabled();

		std::string suffix;
		std::string firstRoot;
		std::string secondRoot;

		if( StartsWith(normalized, usermapsPrefix) )
		{
			suffix = normalized.substr(usermapsPrefix.size());
			firstRoot = JoinPath(HomeRoot(), "usermaps");
			secondRoot = JoinPath(BaseRoot(), "usermaps");
		}
		else if( StartsWith(normalized, "mods/") )
		{
			const std::string modRoute = normalized.substr(std::string("mods/").size());
			const std::size_t slashPos = modRoute.find('/');
			if( slashPos == std::string::npos )
				return {};

			const std::string modName = modRoute.substr(0, slashPos);
			if( modName.empty() )
				return {};

			if( !queryMods )
			{
				const std::string currentMod = ModUrlName();
				if( modName != currentMod )
					return {};
			}

			suffix = modRoute.substr(slashPos + 1);
			if( suffix.empty() )
				return {};

			firstRoot = JoinPath(HomeRoot(), "mods/" + modName);
			secondRoot = JoinPath(BaseRoot(), "mods/" + modName);
		}
		else
		{
			return {};
		}

		auto checkRoot = [&]( const std::string &root ) -> std::string
		{
			if( root.empty() )
				return {};

			const std::string candidate = JoinPath(root, suffix);

			if( !IsInsideRoot(candidate, root) )
				return {};

			if( !IsRegularFile(candidate) )
				return {};

			return candidate;
		};

		std::string found = checkRoot(firstRoot);
		if( !found.empty() )
			return found;

		return checkRoot(secondRoot);
	}

	static std::vector<FileEntry> BuildManifest(bool queryMods)
	{
		std::vector<FileEntry> entries;
		std::set<std::string> seen;

#ifdef _WIN32
		std::function<void(const std::string &, const std::string &)> addRoot;
		addRoot = [&]( const std::string &root, const std::string &routePrefix )
		{
			if( root.empty() )
				return;

			const std::string search = ToSystemPath(JoinPath(root, "*"));
			WIN32_FIND_DATAA findData {};
			HANDLE hFind = FindFirstFileA(search.c_str(), &findData);
			if( hFind == INVALID_HANDLE_VALUE )
				return;

			do
			{
				const char *name = findData.cFileName;
				if( !name || !*name )
					continue;

				if( std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0 )
					continue;

				const std::string childRoute = NormalizePath(routePrefix + name);
				const std::string childPath = JoinPath(root, name);

				if( ( findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0 )
				{
					addRoot(childPath, childRoute + "/");
					continue;
				}

				if( !IsAllowedExtension(childRoute) )
					continue;

				if( childRoute.empty() || seen.find(childRoute) != seen.end() )
					continue;

				FileEntry entry;
				entry.route = childRoute;
				entry.diskPath = childPath;
				entry.size = ( static_cast<std::uintmax_t>(findData.nFileSizeHigh) << 32 ) | static_cast<std::uintmax_t>(findData.nFileSizeLow);

				seen.insert(childRoute);
				entries.push_back(std::move(entry));
			} while( FindNextFileA(hFind, &findData) );

			FindClose(hFind);
		};

		addRoot(JoinPath(HomeRoot(), "usermaps"), "usermaps/");
		if( BaseRoot() != HomeRoot() )
			addRoot(JoinPath(BaseRoot(), "usermaps"), "usermaps/");

		if( queryMods )
		{
			const std::vector<std::string> modNames = DiscoverModNames();
			for( const std::string &modName : modNames )
			{
				addRoot(JoinPath(HomeRoot(), "mods/" + modName), "mods/" + modName + "/");
				if( BaseRoot() != HomeRoot() )
					addRoot(JoinPath(BaseRoot(), "mods/" + modName), "mods/" + modName + "/");
			}
		}
		else
		{
			const std::string modName = ModUrlName();
			if( !modName.empty() )
			{
				addRoot(JoinPath(HomeRoot(), g_fsGame), "mods/" + modName + "/");
				if( BaseRoot() != HomeRoot() )
					addRoot(JoinPath(BaseRoot(), g_fsGame), "mods/" + modName + "/");
			}
		}

		std::sort(entries.begin(), entries.end(), []( const FileEntry &a, const FileEntry &b )
		{
			return a.route < b.route;
		});

		return entries;
#else
		std::function<void(const std::string &, const std::string &)> addRoot;
		addRoot = [&]( const std::string &root, const std::string &routePrefix )
		{
			if( root.empty() )
				return;

			const fs::path rootPath(root);
			std::error_code ec;
			if( !fs::exists(rootPath, ec) || !fs::is_directory(rootPath, ec) )
				return;

			const fs::directory_options opts = fs::directory_options::skip_permission_denied;
			for( const fs::directory_entry &dirEntry : fs::recursive_directory_iterator(rootPath, opts, ec) )
			{
				if( ec )
					break;

				std::error_code statusEc;
				if( !dirEntry.is_regular_file(statusEc) )
					continue;

				const fs::path filePath = dirEntry.path();
				const fs::path relative = filePath.lexically_relative(rootPath);
				if( relative.empty() )
					continue;

				const std::string route = NormalizePath(routePrefix + relative.generic_string());
				if( route.empty() )
					continue;

				if( !IsAllowedExtension(route) )
					continue;

				if( seen.find(route) != seen.end() )
					continue;

				FileEntry fileEntry;
				fileEntry.route = route;
				fileEntry.diskPath = NormalizePath(filePath.string());
				fileEntry.size = static_cast<std::uintmax_t>(fs::file_size(filePath, statusEc));

				if( statusEc )
					continue;

				seen.insert(route);
				entries.push_back(std::move(fileEntry));
			}
		};

		addRoot(JoinPath(HomeRoot(), "usermaps"), "usermaps/");
		if( BaseRoot() != HomeRoot() )
			addRoot(JoinPath(BaseRoot(), "usermaps"), "usermaps/");

		const std::string modName = ModUrlName();
		if( !modName.empty() )
		{
			addRoot(JoinPath(HomeRoot(), g_fsGame), "mods/" + modName + "/");
			if( BaseRoot() != HomeRoot() )
				addRoot(JoinPath(BaseRoot(), g_fsGame), "mods/" + modName + "/");
		}

		std::sort(entries.begin(), entries.end(), []( const FileEntry &a, const FileEntry &b )
		{
			return a.route < b.route;
		});

		return entries;
#endif
	}

	static void InsertTree(TreeNode &root, const FileEntry &entry)
	{
		const std::vector<std::string> parts = SplitRoute(entry.route);
		TreeNode *node = &root;
		std::string prefix;

		for( const std::string &part : parts )
		{
			if( !prefix.empty() )
				prefix.push_back('/');
			prefix += part;

			TreeNode &child = node->children[part];
			if( child.name.empty() )
				child.name = part;
			if( child.route.empty() )
				child.route = prefix;
			node = &child;
		}

		node->isFile = true;
		node->route = entry.route;
		node->size = entry.size;
	}

	static TreeNode BuildTree(const std::vector<FileEntry> &files)
	{
		TreeNode root;
		for( const auto &entry : files )
			InsertTree(root, entry);

		auto ensureFolder = [&]( const std::string &route )
		{
			const std::vector<std::string> parts = SplitRoute(route);
			TreeNode *node = &root;
			std::string prefix;
			for( const std::string &part : parts )
			{
				if( !prefix.empty() )
					prefix.push_back('/');
				prefix += part;

				TreeNode &child = node->children[part];
				if( child.name.empty() )
					child.name = part;
				if( child.route.empty() )
					child.route = prefix;
				node = &child;
			}
		};

		ensureFolder("usermaps");
		const std::string modName = ModUrlName();
		if( !modName.empty() )
			ensureFolder("mods/" + modName);

		auto computeSizes = [&]( auto &&self, TreeNode &node ) -> std::uintmax_t
		{
			if( node.isFile )
				return node.size;

			std::uintmax_t total = 0;
			for( auto &pair : node.children )
				total += self(self, pair.second);

			node.size = total;
			return total;
		};

		computeSizes(computeSizes, root);
		return root;
	}

	static const TreeNode *FindTreeNode(const TreeNode &root, const std::string &route)
	{
		const std::vector<std::string> parts = SplitRoute(route);
		const TreeNode *node = &root;
		for( const std::string &part : parts )
		{
			auto it = node->children.find(part);
			if( it == node->children.end() )
				return nullptr;
			node = &it->second;
		}
		return node;
	}

	static std::string ParentRoute(const std::string &route)
	{
		std::vector<std::string> parts = SplitRoute(route);
		if( parts.empty() )
			return {};
		parts.pop_back();

		std::string out;
		for( const std::string &part : parts )
		{
			if( !out.empty() )
				out.push_back('/');
			out += part;
		}
		return out;
	}

	static std::string FileIconClass(const std::string &name)
	{
		if( EndsWithInsensitive(name, ".iwd") )
			return "archive";
		if( EndsWithInsensitive(name, ".ff") )
			return "unknown";
		return "generic";
	}

	static std::string FileIconLabel(const std::string &name)
	{
		if( EndsWithInsensitive(name, ".iwd") )
			return "IWD";
		if( EndsWithInsensitive(name, ".ff") )
			return "FF";
		return "FILE";
	}

	static std::string BuildErrorHtml(int code, const std::string &title, const std::string &message)
	{
		const std::string pageTitle = StripColorCodes(CvarString("sv_hostname"));
		const std::string hostTitle = pageTitle.empty() ? std::string("CoD4X") : pageTitle;

		std::string html;
		html += "<!doctype html><html><head><meta charset=\"utf-8\">";
		html += "<title>";
		html += HtmlEscape(hostTitle);
		html += "</title>";
		html += "<style>";
		html += "body{margin:0;min-height:100vh;display:flex;align-items:center;justify-content:center;overflow:hidden;font-family:Arial,sans-serif;background:radial-gradient(circle at top,#202020 0,#111 52%,#080808 100%);color:#fff}";
		html += ".card{position:relative;width:min(560px,calc(100vw - 32px));padding:38px 36px 32px;border:1px solid rgba(255,255,255,.08);border-radius:24px;background:rgba(18,18,20,.94);box-shadow:0 18px 60px rgba(0,0,0,.45);animation:rise .6s ease, drift 4s ease-in-out infinite}";
		html += ".chip{display:inline-block;margin-bottom:18px;padding:7px 12px;border-radius:999px;background:rgba(255,255,255,.06);color:#d9d9d9;font-size:12px;letter-spacing:.12em;text-transform:uppercase}";
		html += ".code{font-size:74px;line-height:1;font-weight:700;letter-spacing:-.04em;color:#fff;text-shadow:0 0 24px rgba(255,255,255,.18)}";
		html += ".title{margin-top:14px;font-size:22px;font-weight:700;color:#f5f5f5}";
		html += ".msg{margin-top:10px;font-size:15px;line-height:1.6;color:#b9b9b9}";
		html += ".glow{position:absolute;inset:auto -70px -70px auto;width:220px;height:220px;border-radius:50%;background:radial-gradient(circle,rgba(127,212,255,.26),rgba(127,212,255,0) 68%);filter:blur(3px);animation:pulse 3s ease-in-out infinite}";
		html += "@keyframes rise{from{opacity:0;transform:translateY(26px) scale(.97)}to{opacity:1;transform:translateY(0) scale(1)}}";
		html += "@keyframes drift{0%,100%{transform:translateY(0)}50%{transform:translateY(-6px)}}";
		html += "@keyframes pulse{0%,100%{opacity:.7;transform:scale(.92)}50%{opacity:1;transform:scale(1.05)}}";
		html += "</style></head><body>";
		html += "<div class=\"card\"><div class=\"glow\"></div><div class=\"chip\">HTTP ERROR</div><div class=\"code\">";
		html += std::to_string(code);
		html += "</div><div class=\"title\">";
		html += HtmlEscape(title);
		html += "</div><div class=\"msg\">";
		html += HtmlEscape(message);
		html += "</div></div></body></html>";
		return html;
	}

	static std::string HumanSize(std::uintmax_t bytes)
	{
		static const char *units[] = { "B", "KB", "MB", "GB", "TB" };
		double value = static_cast<double>(bytes);
		std::size_t unit = 0;

		while( value >= 1024.0 && unit + 1 < ( sizeof(units) / sizeof(units[0]) ) )
		{
			value /= 1024.0;
			++unit;
		}

		char buffer[64] = {};
		if( unit == 0 )
			std::snprintf(buffer, sizeof(buffer), "%llu %s", static_cast<unsigned long long>(bytes), units[unit]);
		else
			std::snprintf(buffer, sizeof(buffer), "%.1f %s", value, units[unit]);

		return buffer;
	}

	static std::string BuildDirectoryHtml(const TreeNode &root, const std::string &route, const std::string &pageTitle)
	{
		const TreeNode *node = FindTreeNode(root, route);
		if( !node )
			return {};

		std::vector<const TreeNode *> folders;
		std::vector<const TreeNode *> files;
		for( const auto &pair : node->children )
		{
			if( pair.second.isFile )
				files.push_back(&pair.second);
			else
				folders.push_back(&pair.second);
		}

		auto buildLink = []( const std::string &routeValue, bool folder ) -> std::string
		{
			std::string link = "/";
			link += routeValue;
			if( folder && !routeValue.empty() && link.back() != '/' )
				link.push_back('/');
			return link;
		};

		std::string html;
		html += "<!doctype html><html><head><meta charset=\"utf-8\">";
		html += "<title>";
		html += HtmlEscape(pageTitle);
		html += "</title>";
		html += "<style>body{font-family:Arial,sans-serif;background:#111;color:#eee;padding:24px}h1{font-size:24px;margin:0 0 8px}a{color:#7fd4ff;text-decoration:none}a:hover{text-decoration:underline}.crumbs{color:#bbb;margin:0 0 16px}.list{display:flex;flex-direction:column;gap:10px}.section{border:1px solid #2b2b2b;border-radius:8px;background:#171717;padding:10px 12px}.section h2{font-size:14px;margin:0 0 8px;color:#ddd}.item{padding:5px 0}.item span{color:#888;font-size:12px;margin-left:6px}.parent{margin-bottom:12px}.folder-item,.file-item{display:flex;align-items:center;gap:10px}.item-meta{color:#888;font-size:12px}.file-icon{display:inline-flex;align-items:center;justify-content:center;min-width:42px;height:22px;padding:0 10px;border-radius:6px;font-size:11px;font-weight:700;letter-spacing:.08em;box-sizing:border-box}.file-icon.archive{background:linear-gradient(180deg,#ffcf7a,#e4901b);color:#241400;box-shadow:0 0 18px rgba(228,144,27,.22)}.file-icon.unknown{background:rgba(255,255,255,.08);color:#f4f4f4;border:1px solid rgba(255,255,255,.14)}.file-icon.generic{background:rgba(127,212,255,.08);color:#7fd4ff;border:1px solid rgba(127,212,255,.12)}</style>";
		html += "</head><body>";
		html += "<h1>";
		html += HtmlEscape(pageTitle);
		html += "</h1>";
		html += "<div class=\"crumbs\">";
		html += "<a href=\"/\">./root/</a>";
		if( !route.empty() )
		{
			std::vector<std::string> parts = SplitRoute(route);
			std::string crumbPath;
			for( const std::string &part : parts )
			{
				if( !crumbPath.empty() )
					crumbPath.push_back('/');
				crumbPath += part;
				html += " / <a href=\"/";
				html += HtmlEscape(crumbPath);
				html += "/\">";
				html += HtmlEscape(part);
				html += "</a>";
			}
		}
		html += "</div>";

		if( !route.empty() )
		{
			const std::string parent = ParentRoute(route);
			html += "<div class=\"parent\"><a href=\"";
			html += parent.empty() ? "/" : "/" + HtmlEscape(parent) + "/";
			html += "\">..</a></div>";
		}

		html += "<div class=\"list\">";
		if( !folders.empty() )
		{
			html += "<div class=\"section\"><h2>Folders</h2>";
			for( const TreeNode *folder : folders )
			{
				html += "<div class=\"item folder-item\"><a href=\"";
				html += buildLink(folder->route, true);
				html += "\">";
				html += HtmlEscape(folder->name);
				html += "/</a>";
				if( folder->size > 0 )
				{
					html += "<span class=\"item-meta\">";
					html += HumanSize(folder->size);
					html += "</span>";
				}
				html += "</div>";
			}
			html += "</div>";
		}

		if( !files.empty() )
		{
			html += "<div class=\"section\"><h2>Files</h2>";
			for( const TreeNode *file : files )
			{
				html += "<div class=\"item file-item\"><span class=\"file-icon ";
				html += FileIconClass(file->name);
				html += "\">";
				html += FileIconLabel(file->name);
				html += "</span><a href=\"";
				html += buildLink(file->route, false);
				html += "\">";
				html += HtmlEscape(file->name);
				html += "</a>";
				if( file->size > 0 )
				{
					html += "<span class=\"item-meta\">";
					html += HumanSize(file->size);
					html += "</span>";
				}
				html += "</div>";
			}
			html += "</div>";
		}

		if( folders.empty() && files.empty() )
			html += "<div class=\"section\">Empty directory</div>";

		html += "</div></body></html>";
		return html;
	}

	static std::string BuildModsLandingHtml(const std::string &pageTitle)
	{
		const bool queryMods = QueryModsEnabled();
		std::vector<std::string> modNames;
		if( queryMods )
			modNames = DiscoverModNames();
		else
		{
			const std::string modName = ModUrlName();
			if( !modName.empty() )
				modNames.push_back(modName);
		}
		std::string html;
		html += "<!doctype html><html><head><meta charset=\"utf-8\">";
		html += "<title>";
		html += HtmlEscape(pageTitle);
		html += "</title>";
		html += "<style>body{font-family:Arial,sans-serif;background:#111;color:#eee;padding:24px}h1{font-size:24px;margin:0 0 8px}a{color:#7fd4ff;text-decoration:none}a:hover{text-decoration:underline}.crumbs{color:#bbb;margin:0 0 16px}.section{border:1px solid #2b2b2b;border-radius:8px;background:#171717;padding:10px 12px}.section h2{font-size:14px;margin:0 0 8px;color:#ddd}.item{padding:4px 0}.parent{margin-bottom:12px}</style>";
		html += "</head><body>";
		html += "<h1>";
		html += HtmlEscape(pageTitle);
		html += "</h1>";
		html += "<div class=\"crumbs\"><a href=\"/\">./root/</a> / mods</div>";
		html += "<div class=\"parent\"><a href=\"/\">..</a></div>";
		html += "<div class=\"section\"><h2>Folders</h2>";
		if( modNames.empty() )
		{
			html += "<div class=\"item\">Empty directory</div>";
		}
		else
		{
			for( const std::string &modName : modNames )
			{
				if( modName.empty() )
					continue;

				html += "<div class=\"item\"><a href=\"/mods/";
				html += HtmlEscape(modName);
				html += "/\">";
				html += HtmlEscape(modName);
				html += "/</a></div>";
			}
		}
		html += "</div>";
		html += "</body></html>";
		return html;
	}

	static std::string BuildManifestText()
	{
		const auto files = BuildManifest(QueryModsEnabled());
		std::string text;
		for( const auto &entry : files )
		{
			text += "/";
			text += entry.route;
			text += "\n";
		}
		return text;
	}

	static bool SendStatusBody(socket_t sock, int code, const char *status, const char *contentType, const std::string &body, bool head)
	{
		std::string header;
		header += "HTTP/1.1 ";
		header += std::to_string(code);
		header += " ";
		header += status;
		header += "\r\nContent-Type: ";
		header += contentType;
		header += "\r\nContent-Length: ";
		header += std::to_string(body.size());
		header += "\r\nConnection: close\r\n\r\n";

		if( !SendString(sock, header) )
			return false;

		if( !head && !body.empty() )
			return SendString(sock, body);

		return true;
	}

	static bool SendErrorPage(socket_t sock, int code, const std::string &title, const std::string &message, bool head)
	{
		const std::string html = BuildErrorHtml(code, title, message);
		return SendStatusBody(sock, code, title.c_str(), "text/html; charset=utf-8", html, head);
	}

	static bool SendRedirect(socket_t sock, const std::string &location, bool head)
	{
		std::string header;
		header += "HTTP/1.1 301 Moved Permanently\r\nLocation: ";
		header += location;
		header += "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
		if( !SendString(sock, header) )
			return false;
		(void)head;
		return true;
	}

	static bool SendFile(socket_t sock, const std::string &path, bool head)
	{
		std::ifstream file(ToSystemPath(path), std::ios::binary | std::ios::ate);
		if( !file.is_open() )
			return SendErrorPage(sock, 500, "Internal Server Error", "The file could not be opened.", head);

		const std::streampos endPos = file.tellg();
		const std::uintmax_t size = endPos < 0 ? 0 : static_cast<std::uintmax_t>(endPos);
		file.seekg(0, std::ios::beg);

		std::string header;
		header += "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: ";
		header += std::to_string(size);
		header += "\r\nConnection: close\r\n\r\n";

		if( !SendString(sock, header) )
			return false;

		if( head )
			return true;

		std::array<char, 8192> buffer {};
		while( file )
		{
			file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
			const std::streamsize read = file.gcount();
			if( read > 0 && !SendAll(sock, buffer.data(), static_cast<int>(read)) )
				return false;
		}

		return true;
	}

	static void HandleClient(socket_t client)
	{
		std::array<char, 8192> buffer {};
		const int received = static_cast<int>(recv(client, buffer.data(), static_cast<int>(buffer.size()) - 1, 0));
		if( received <= 0 )
		{
			CloseSocket(client);
			return;
		}

		buffer[received] = '\0';
		std::string request(buffer.data());
		const auto lineEnd = request.find("\r\n");
		std::string requestLine = lineEnd == std::string::npos ? request : request.substr(0, lineEnd);
		requestLine = Trim(requestLine);

		const auto firstSpace = requestLine.find(' ');
		const auto secondSpace = firstSpace == std::string::npos ? std::string::npos : requestLine.find(' ', firstSpace + 1);
		if( firstSpace == std::string::npos || secondSpace == std::string::npos )
		{
			SendErrorPage(client, 400, "Bad Request", "The request could not be understood.", false);
			CloseSocket(client);
			return;
		}

		const std::string method = requestLine.substr(0, firstSpace);
		std::string target = requestLine.substr(firstSpace + 1, secondSpace - firstSpace - 1);
		const bool head = ToLower(method) == "head";

		if( ToLower(method) != "get" && !head )
		{
			SendErrorPage(client, 405, "Method Not Allowed", "This endpoint accepts GET and HEAD only.", false);
			CloseSocket(client);
			return;
		}

		const auto queryPos = target.find('?');
		if( queryPos != std::string::npos )
			target.erase(queryPos);

		const bool hadTrailingSlash = !target.empty() && target.back() == '/';
		target = NormalizeSlashes(UrlDecode(target));
		while( target.size() > 1 && !target.empty() && target.back() == '/' )
			target.pop_back();
		if( target == "/" )
			target.clear();

		const bool queryMods = QueryModsEnabled();
		const auto files = BuildManifest(queryMods);
		const TreeNode tree = BuildTree(files);
		const std::string pageTitle = [&]() -> std::string
		{
			const std::string title = StripColorCodes(CvarString("sv_hostname"));
			return title.empty() ? std::string("FastDL") : title;
		}();

		const TreeNode *dirNode = FindTreeNode(tree, target);
		if( dirNode && !dirNode->isFile )
		{
			if( !target.empty() && !hadTrailingSlash )
			{
				const std::string location = "/" + target + "/";
				SendRedirect(client, location, head);
				CloseSocket(client);
				return;
			}

			if( target == "mods" && ( queryMods || !g_fsGame.empty() ) )
			{
				const std::string html = BuildModsLandingHtml(pageTitle);
				SendStatusBody(client, 200, "OK", "text/html; charset=utf-8", html, head);
				CloseSocket(client);
				return;
			}

			const std::string html = BuildDirectoryHtml(tree, target, pageTitle);
			SendStatusBody(client, 200, "OK", "text/html; charset=utf-8", html, head);
			CloseSocket(client);
			return;
		}

		if( target == "manifest.txt" || target == "/manifest.txt" )
		{
			const std::string text = BuildManifestText();
			SendStatusBody(client, 200, "OK", "text/plain; charset=utf-8", text, head);
			CloseSocket(client);
			return;
		}

		if( !IsAllowedExtension(target) )
		{
			SendErrorPage(client, 403, "Forbidden", "This server only exposes .iwd and .ff files.", false);
			CloseSocket(client);
			return;
		}

		const std::string filePath = ResolveExistingPath(target);
		if( filePath.empty() )
		{
			SendErrorPage(client, 404, "Not Found", "The requested file was not found.", false);
			CloseSocket(client);
			return;
		}

		if( !SendFile(client, filePath, head) )
			Plugin_PrintWarning("^3[fastdl]^7 failed to stream '%s'\n", filePath.c_str());

		CloseSocket(client);
	}

	static bool OpenListener()
	{
		CloseSocket(g_listenSocket);
		g_listenSocket = kInvalidSocket;

		socket_t sock = static_cast<socket_t>(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
		if( sock == kInvalidSocket )
			return false;

		int opt = 1;
		setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<char *>(&opt), sizeof(opt));

		sockaddr_in addr {};
		addr.sin_family = AF_INET;
		addr.sin_addr.s_addr = htonl(INADDR_ANY);
		addr.sin_port = htons(static_cast<u_short>(g_port));

		if( bind(sock, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0 )
		{
			CloseSocket(sock);
			return false;
		}

		if( listen(sock, 16) != 0 )
		{
			CloseSocket(sock);
			return false;
		}

		g_listenSocket = sock;
		return true;
	}

	static void ServerLoop()
	{
		while( g_running.load() )
		{
			sockaddr_in clientAddr {};
#ifdef _WIN32
			int clientLen = sizeof(clientAddr);
#else
			socklen_t clientLen = sizeof(clientAddr);
#endif
			const socket_t client = static_cast<socket_t>(accept(g_listenSocket, reinterpret_cast<sockaddr *>(&clientAddr), &clientLen));
			if( client == kInvalidSocket )
			{
				if( g_running.load() )
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
				continue;
			}

			std::thread(&HandleClient, client).detach();
		}
	}

	static void StopServer()
	{
		if( !g_running.exchange(false) )
			return;

		ShutdownSocket(g_listenSocket);
		CloseSocket(g_listenSocket);
		g_listenSocket = kInvalidSocket;

		if( g_serverThread.joinable() )
			g_serverThread.join();
	}

	static void StartServer()
	{
		StopServer();

		ReadPaths();
		g_port = QueryPort();

		if( !OpenListener() )
		{
			Plugin_PrintWarning("^3[fastdl]^7 failed to bind TCP listener on port %d\n", g_port);
			return;
		}

		g_running.store(true);
		g_serverThread = std::thread(ServerLoop);

		Plugin_Printf("^2HTTP server opened on port: %d\n", g_port);
	}
}

PCL int OnInit()
{
#ifdef _WIN32
	WSADATA wsaData {};
	if( WSAStartup(MAKEWORD(2, 2), &wsaData) != 0 )
	{
		Plugin_PrintWarning("^3[fastdl]^7 WSAStartup failed\n");
		return 0;
	}
#endif

	fastdl::StartServer();
	return 0;
}

PCL void OnSpawnServer()
{
	fastdl::StartServer();
}

PCL void OnPreGameRestart(int savepersist)
{
	(void)savepersist;
	fastdl::StartServer();
}

PCL void OnPostFastRestart()
{
	fastdl::StartServer();
}

PCL void OnTerminate()
{
	fastdl::StopServer();
#ifdef _WIN32
	WSACleanup();
#endif
}

PCL void OnInfoRequest(pluginInfo_t *info)
{
	info->handlerVersion.major = PLUGIN_HANDLER_VERSION_MAJOR;
	info->handlerVersion.minor = PLUGIN_HANDLER_VERSION_MINOR;

	info->pluginVersion.major = 1;
	info->pluginVersion.minor = 0;

	std::strncpy(info->fullName, "fastdl", sizeof(info->fullName));
	std::strncpy(info->shortDescription, "Serves fastdl files for usermaps and mods.", sizeof(info->shortDescription));
	std::strncpy(info->longDescription,
		"Native TCP HTTP server for CoD4x fastdl. Only .iwd and .ff files from usermaps and fs_game are exposed.",
		sizeof(info->longDescription));
}
