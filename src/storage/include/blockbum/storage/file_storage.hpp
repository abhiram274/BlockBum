#pragma once

#include "blockbum/storage/istorage.hpp"
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <algorithm>

namespace blockbum::storage {

class FileStorageEngine : public IStorageEngine {
public:
    FileStorageEngine() = default;
    ~FileStorageEngine() override {
        close();
    }

    bool open(const std::string& path) override {
        std::lock_guard<std::mutex> lock(mutex_);
        base_dir_ = path;
        try {
            if (!std::filesystem::exists(base_dir_)) {
                std::filesystem::create_directories(base_dir_);
            }
            db_file_ = base_dir_ / "store.bin";
            is_open_ = true;
            load_index();
            return true;
        } catch (...) {
            return false;
        }
    }

    void close() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (is_open_) {
            flush_to_disk();
            is_open_ = false;
        }
    }

    [[nodiscard]] std::optional<std::vector<uint8_t>> get(std::span<const uint8_t> key) const override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!is_open_) return std::nullopt;

        std::string key_str(key.begin(), key.end());
        auto it = memory_map_.find(key_str);
        if (it != memory_map_.end()) {
            return it->second;
        }
        return std::nullopt;
    }

    bool put(std::span<const uint8_t> key, std::span<const uint8_t> value) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!is_open_) return false;

        std::string key_str(key.begin(), key.end());
        memory_map_[key_str] = std::vector<uint8_t>(value.begin(), value.end());
        flush_to_disk();
        return true;
    }

    bool remove(std::span<const uint8_t> key) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!is_open_) return false;

        std::string key_str(key.begin(), key.end());
        if (memory_map_.erase(key_str) > 0) {
            flush_to_disk();
            return true;
        }
        return false;
    }

    [[nodiscard]] bool has(std::span<const uint8_t> key) const override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!is_open_) return false;

        std::string key_str(key.begin(), key.end());
        return memory_map_.find(key_str) != memory_map_.end();
    }

    bool write_batch(const std::vector<WriteOp>& ops) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!is_open_) return false;

        for (const auto& op : ops) {
            std::string key_str(op.key.begin(), op.key.end());
            if (op.is_put) {
                memory_map_[key_str] = op.value;
            } else {
                memory_map_.erase(key_str);
            }
        }
        flush_to_disk();
        return true;
    }

    [[nodiscard]] bool last_load_corrupted() const noexcept { return corrupted_on_load_; }

private:
    static uint64_t fnv1a_64(const uint8_t* data, size_t len) noexcept {
        uint64_t h = 14695981039346656037ULL;
        for (size_t i = 0; i < len; ++i) {
            h ^= data[i];
            h *= 1099511628211ULL;
        }
        return h;
    }

    void load_index() {
        corrupted_on_load_ = false;
        if (!std::filesystem::exists(db_file_)) {
            std::filesystem::path tmp_file = db_file_.string() + ".tmp";
            if (std::filesystem::exists(tmp_file)) {
                std::error_code ec;
                std::filesystem::copy_file(tmp_file, db_file_, std::filesystem::copy_options::overwrite_existing, ec);
            } else {
                return;
            }
        }
        std::ifstream file(db_file_, std::ios::binary);
        if (!file.is_open()) return;

        std::vector<uint8_t> raw((std::istreambuf_iterator<char>(file)),
                                  std::istreambuf_iterator<char>());
        if (raw.empty()) return;

        // Verify "BBDB" integrity envelope (4B magic + body + 8B FNV-1a checksum) when present
        size_t pos = 0;
        size_t end_pos = raw.size();
        if (raw.size() >= 12 && raw[0] == 'B' && raw[1] == 'B' && raw[2] == 'D' && raw[3] == 'B') {
            uint64_t stored_crc = 0;
            std::memcpy(&stored_crc, raw.data() + raw.size() - 8, 8);
            uint64_t calc_crc = fnv1a_64(raw.data() + 4, raw.size() - 12);
            if (stored_crc != calc_crc) {
                memory_map_.clear();
                corrupted_on_load_ = true;
                return;
            }
            pos = 4;
            end_pos = raw.size() - 8;
        }

        // Detect corruption/truncation instead of silently swallowing half-written records
        constexpr uint32_t MAX_STORAGE_ENTRY_BYTES = 64U * 1024U * 1024U;
        memory_map_.clear();
        while (pos < end_pos) {
            if (end_pos - pos < 4) { memory_map_.clear(); corrupted_on_load_ = true; return; }
            uint32_t klen = 0;
            std::memcpy(&klen, raw.data() + pos, 4);
            pos += 4;
            if (klen > MAX_STORAGE_ENTRY_BYTES || end_pos - pos < klen) {
                memory_map_.clear(); corrupted_on_load_ = true; return;
            }
            std::string key(reinterpret_cast<const char*>(raw.data() + pos), klen);
            pos += klen;

            if (end_pos - pos < 4) { memory_map_.clear(); corrupted_on_load_ = true; return; }
            uint32_t vlen = 0;
            std::memcpy(&vlen, raw.data() + pos, 4);
            pos += 4;
            if (vlen > MAX_STORAGE_ENTRY_BYTES || end_pos - pos < vlen) {
                memory_map_.clear(); corrupted_on_load_ = true; return;
            }
            std::vector<uint8_t> val(raw.begin() + static_cast<std::ptrdiff_t>(pos),
                                     raw.begin() + static_cast<std::ptrdiff_t>(pos + vlen));
            pos += vlen;

            memory_map_[std::move(key)] = std::move(val);
        }
    }

    void flush_to_disk() const {
        if (!is_open_ || db_file_.empty()) return;
        std::filesystem::path tmp_file = db_file_.string() + ".tmp";
        std::ofstream file(tmp_file, std::ios::binary | std::ios::trunc);
        if (!file.is_open()) return;

        std::vector<uint8_t> body;
        for (const auto& [k, v] : memory_map_) {
            uint32_t klen = static_cast<uint32_t>(k.size());
            const uint8_t* kp = reinterpret_cast<const uint8_t*>(&klen);
            body.insert(body.end(), kp, kp + 4);
            body.insert(body.end(), k.begin(), k.end());

            uint32_t vlen = static_cast<uint32_t>(v.size());
            const uint8_t* vp = reinterpret_cast<const uint8_t*>(&vlen);
            body.insert(body.end(), vp, vp + 4);
            body.insert(body.end(), v.begin(), v.end());
        }

        const uint8_t magic[4] = {'B', 'B', 'D', 'B'};
        uint64_t crc = fnv1a_64(body.data(), body.size());
        file.write(reinterpret_cast<const char*>(magic), 4);
        if (!body.empty()) {
            file.write(reinterpret_cast<const char*>(body.data()), static_cast<std::streamsize>(body.size()));
        }
        file.write(reinterpret_cast<const char*>(&crc), 8);
        file.flush();
        file.close();

        std::error_code ec;
        std::filesystem::rename(tmp_file, db_file_, ec);
        if (ec) {
            ec.clear();
            std::filesystem::copy_file(tmp_file, db_file_, std::filesystem::copy_options::overwrite_existing, ec);
            std::filesystem::remove(tmp_file, ec);
        }
    }

    std::filesystem::path base_dir_;
    std::filesystem::path db_file_;
    bool is_open_{false};
    bool corrupted_on_load_{false};
    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::vector<uint8_t>> memory_map_;
};

} // namespace blockbum::storage
