#include "capsule/secret.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <utility>

namespace capsule
{
    namespace sdk
    {
        bool SecretProvider::has(const std::string &name) const
        {
            std::string value;
            return get(name, value);
        }

        bool MemorySecretProvider::add(const std::string &name,
                                       const std::string &value)
        {
            if (name.empty())
                return false;
            std::lock_guard<std::mutex> lock(mutex_);
            values_[name] = value;
            return true;
        }

        bool MemorySecretProvider::get(const std::string &name,
                                       std::string &value) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = values_.find(name);
            if (it == values_.end())
                return false;
            value = it->second;
            return true;
        }

        EnvSecretProvider::EnvSecretProvider(
            std::vector<std::string> allowed_names)
            : allowed_names_(std::move(allowed_names))
        {
        }

        bool EnvSecretProvider::allowed(const std::string &name) const
        {
            return std::find(allowed_names_.begin(), allowed_names_.end(),
                             name) != allowed_names_.end();
        }

        bool EnvSecretProvider::get(const std::string &name,
                                    std::string &value) const
        {
            if (!allowed(name))
                return false;
            const char *environment = std::getenv(name.c_str());
            if (!environment)
                return false;
            value = environment;
            return true;
        }

        bool FilesystemSecretProvider::validName(const std::string &name)
        {
            if (name.empty() || name == "." || name == "..")
                return false;
            for (char ch : name)
            {
                if (ch == '/' || ch == '\\')
                    return false;
            }
            return true;
        }

        FilesystemSecretProvider::FilesystemSecretProvider(
            std::string root, bool require_owner_only)
            : root_(std::move(root)), require_owner_only_(require_owner_only)
        {
        }

        bool FilesystemSecretProvider::get(const std::string &name,
                                           std::string &value) const
        {
            if (root_.empty() || !validName(name))
                return false;

            const std::string path = root_ + "/" + name;
            struct stat info;
            if (lstat(path.c_str(), &info) != 0)
                return false;
            if (!S_ISREG(info.st_mode))
                return false;
            if (require_owner_only_ &&
                (info.st_mode & (S_IRWXG | S_IRWXO)) != 0)
                return false;

            std::ifstream input(path, std::ios::binary);
            if (!input)
                return false;
            value.assign(std::istreambuf_iterator<char>(input),
                         std::istreambuf_iterator<char>());
            return true;
        }
    }
}