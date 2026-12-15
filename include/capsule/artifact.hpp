#ifndef CAPSULE_ARTIFACT_HPP
#define CAPSULE_ARTIFACT_HPP

#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace capsule
{
    namespace sdk
    {
        struct Artifact
        {
            std::string key;
            std::string content_type;
            std::string metadata_json;
            std::string data;
        };

        class ArtifactStore
        {
        public:
            virtual ~ArtifactStore() = default;

            virtual bool put(const Artifact &artifact) = 0;
            // Network-backed stores bound the transfer by timeoutMs; local
            // stores ignore it and run put().
            virtual bool put(const Artifact &artifact, int timeoutMs)
            {
                (void)timeoutMs;
                return put(artifact);
            }
            virtual bool get(const std::string &key, Artifact &out) const = 0;
            virtual bool exists(const std::string &key) const = 0;
            virtual bool remove(const std::string &key) = 0;
            virtual std::vector<std::string> list(
                const std::string &prefix = "") const = 0;
        };

        class MemoryArtifactStore : public ArtifactStore
        {
        public:
            bool put(const Artifact &artifact) override;
            bool get(const std::string &key, Artifact &out) const override;
            bool exists(const std::string &key) const override;
            bool remove(const std::string &key) override;
            std::vector<std::string> list(
                const std::string &prefix = "") const override;

        private:
            mutable std::mutex mutex_;
            std::map<std::string, Artifact> artifacts_;
        };

        class FilesystemArtifactStore : public ArtifactStore
        {
        public:
            explicit FilesystemArtifactStore(std::string root);

            bool ok() const { return ok_; }

            bool put(const Artifact &artifact) override;
            bool get(const std::string &key, Artifact &out) const override;
            bool exists(const std::string &key) const override;
            bool remove(const std::string &key) override;
            std::vector<std::string> list(
                const std::string &prefix = "") const override;

            static bool validKey(const std::string &key);

        private:
            bool ensureDirectory(const std::string &path) const;
            std::string pathFor(const std::string &key) const;

            mutable std::mutex mutex_;
            std::string root_;
            bool ok_ = false;
        };
    }
}

#endif