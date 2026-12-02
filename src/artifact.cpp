#include "capsule/artifact.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <utility>

namespace capsule
{
    namespace sdk
    {
        namespace
        {
            void collectFiles(const std::string &root,
                              const std::string &relative,
                              const std::string &prefix,
                              std::vector<std::string> &out)
            {
                const std::string directory =
                    relative.empty() ? root : root + "/" + relative;
                DIR *dir = opendir(directory.c_str());
                if (!dir)
                    return;

                struct dirent *entry = nullptr;
                while ((entry = readdir(dir)) != nullptr)
                {
                    const std::string name = entry->d_name;
                    if (name == "." || name == "..")
                        continue;

                    const std::string child =
                        relative.empty() ? name : relative + "/" + name;
                    const std::string full = root + "/" + child;
                    struct stat info;
                    if (lstat(full.c_str(), &info) != 0)
                        continue;
                    if (S_ISLNK(info.st_mode))
                        continue;
                    if (S_ISDIR(info.st_mode))
                    {
                        collectFiles(root, child, prefix, out);
                        continue;
                    }
                    if (!S_ISREG(info.st_mode))
                        continue;
                    if (name.size() >= 5 &&
                        name.compare(name.size() - 5, 5, ".meta") == 0)
                        continue;
                    if (name.size() >= 4 &&
                        name.compare(name.size() - 4, 4, ".tmp") == 0)
                        continue;
                    if (!prefix.empty() &&
                        child.compare(0, prefix.size(), prefix) != 0)
                        continue;
                    out.push_back(child);
                }
                closedir(dir);
            }
        }

        bool MemoryArtifactStore::put(const Artifact &artifact)
        {
            if (artifact.key.empty())
                return false;
            std::lock_guard<std::mutex> lock(mutex_);
            artifacts_[artifact.key] = artifact;
            return true;
        }

        bool MemoryArtifactStore::get(const std::string &key,
                                      Artifact &out) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = artifacts_.find(key);
            if (it == artifacts_.end())
                return false;
            out = it->second;
            return true;
        }

        bool MemoryArtifactStore::exists(const std::string &key) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return artifacts_.find(key) != artifacts_.end();
        }

        bool MemoryArtifactStore::remove(const std::string &key)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return artifacts_.erase(key) > 0;
        }

        std::vector<std::string> MemoryArtifactStore::list(
            const std::string &prefix) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            std::vector<std::string> keys;
            for (const auto &entry : artifacts_)
            {
                if (prefix.empty() ||
                    entry.first.compare(0, prefix.size(), prefix) == 0)
                    keys.push_back(entry.first);
            }
            return keys;
        }

        bool FilesystemArtifactStore::validKey(const std::string &key)
        {
            if (key.empty() || key[0] == '/' || key.find('\\') != std::string::npos)
                return false;

            std::string component;
            for (char ch : key)
            {
                if (ch == '/')
                {
                    if (component.empty() || component == "." || component == "..")
                        return false;
                    component.clear();
                    continue;
                }
                if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '.' &&
                    ch != '_' && ch != '-')
                    return false;
                component += ch;
            }
            return !component.empty() && component != "." && component != "..";
        }

        FilesystemArtifactStore::FilesystemArtifactStore(std::string root)
            : root_(std::move(root)), ok_(ensureDirectory(root_))
        {
        }

        bool FilesystemArtifactStore::ensureDirectory(
            const std::string &path) const
        {
            if (path.empty())
                return false;

            std::string current;
            std::size_t start = 0;
            if (path[0] == '/')
            {
                current = "/";
                start = 1;
            }

            while (start <= path.size())
            {
                const std::size_t slash = path.find('/', start);
                const std::string component =
                    path.substr(start, slash == std::string::npos
                                           ? std::string::npos
                                           : slash - start);
                if (!component.empty())
                {
                    if (current.empty())
                        current = component;
                    else if (current == "/")
                        current += component;
                    else
                        current += "/" + component;
                    if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST)
                        return false;
                }
                if (slash == std::string::npos)
                    break;
                start = slash + 1;
            }
            return true;
        }

        std::string FilesystemArtifactStore::pathFor(
            const std::string &key) const
        {
            return root_ + "/" + key;
        }

        bool FilesystemArtifactStore::put(const Artifact &artifact)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!ok_ || !validKey(artifact.key))
                return false;

            const std::string path = pathFor(artifact.key);
            const std::size_t slash = path.find_last_of('/');
            if (slash != std::string::npos &&
                !ensureDirectory(path.substr(0, slash)))
                return false;

            const std::string temporary = path + ".tmp";
            {
                std::ofstream output(temporary,
                                     std::ios::binary | std::ios::trunc);
                if (!output)
                    return false;
                output.write(artifact.data.data(),
                             static_cast<std::streamsize>(artifact.data.size()));
                output.flush();
                if (!output)
                {
                    output.close();
                    std::remove(temporary.c_str());
                    return false;
                }
            }
            if (std::rename(temporary.c_str(), path.c_str()) != 0)
            {
                std::remove(temporary.c_str());
                return false;
            }

            const std::string metadata = path + ".meta";
            std::ofstream meta(metadata, std::ios::trunc);
            if (!meta)
                return false;
            meta << artifact.content_type << "\n"
                 << artifact.metadata_json << "\n";
            meta.close();
            return static_cast<bool>(meta);
        }

        bool FilesystemArtifactStore::get(const std::string &key,
                                          Artifact &out) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!ok_ || !validKey(key))
                return false;

            const std::string path = pathFor(key);
            std::ifstream input(path, std::ios::binary);
            if (!input)
                return false;

            out.key = key;
            out.data.assign(std::istreambuf_iterator<char>(input),
                            std::istreambuf_iterator<char>());

            std::ifstream meta(path + ".meta");
            if (meta)
            {
                std::getline(meta, out.content_type);
                std::getline(meta, out.metadata_json);
            }
            return true;
        }

        bool FilesystemArtifactStore::exists(const std::string &key) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!ok_ || !validKey(key))
                return false;
            return access(pathFor(key).c_str(), F_OK) == 0;
        }

        bool FilesystemArtifactStore::remove(const std::string &key)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!ok_ || !validKey(key))
                return false;
            const std::string path = pathFor(key);
            const bool removed = std::remove(path.c_str()) == 0;
            std::remove((path + ".meta").c_str());
            return removed;
        }

        std::vector<std::string> FilesystemArtifactStore::list(
            const std::string &prefix) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            std::vector<std::string> keys;
            if (!ok_)
                return keys;
            collectFiles(root_, "", prefix, keys);
            std::sort(keys.begin(), keys.end());
            return keys;
        }
    }
}