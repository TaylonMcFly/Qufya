#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

namespace aidu::broker {

struct AuditRecord {
    uint64_t seq = 0;
    uint64_t timestamp_ms = 0;
    std::string trace_id;
    std::string subject;
    std::string action;
    std::string target;
    bool allowed = false;
    std::string detail;
    std::string prev_hash;
    std::string entry_hash;
};

class AuditLog {
public:
    explicit AuditLog(std::filesystem::path log_path);

    bool append(const std::string& trace_id,
                const std::string& subject,
                const std::string& action,
                const std::string& target,
                bool allowed,
                const std::string& detail,
                std::string& out_entry_hash);

    bool verify_chain(size_t& out_count, std::string& err_out) const;
    std::string last_hash() const;

private:
    std::string compute_entry_hash(const AuditRecord& r) const;
    void load_tail_locked();

    std::filesystem::path path_;
    mutable std::mutex mu_;
    uint64_t next_seq_ = 1;
    std::string last_hash_;
    bool initialized_ = false;
};

} // namespace aidu::broker
