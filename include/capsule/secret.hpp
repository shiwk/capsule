#ifndef CAPSULE_SECRET_HPP
#define CAPSULE_SECRET_HPP

#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace capsule
{
    namespace sdk
    {
        class SecretProvider
        {
        public:
            virtual ~SecretProvider() = default;
            virtual bool get(const std::string &name,
                             std::string &value) const = 0;
            virtual bool has(const std::string &name) const;
        };

        class MemorySecretProvider : public SecretProvider
        {
        public:
            bool add(const std::string &name, const std::string &value);
            bool get(const std::string &name,
                     std::string &value) const override;

        private:
            mutable std::mutex mutex_;
            std::map<std::string, std::string> values_;
        };

        class EnvSecretProvider : public SecretProvider
        {
        public:
            explicit EnvSecretProvider(std::vector<std::string> allowed_names);
            bool get(const std::string &name,
                     std::string &value) const override;

        private:
            bool allowed(const std::string &name) const;

            std::vector<std::string> allowed_names_;
        };

        class FilesystemSecretProvider : public SecretProvider
        {
        public:
            explicit FilesystemSecretProvider(std::string root,
                                              bool require_owner_only = true);
            bool get(const std::string &name,
                     std::string &value) const override;

            static bool validName(const std::string &name);

        private:
            std::string root_;
            bool require_owner_only_;
        };
    }
}

#endif