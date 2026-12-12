#include "broker/audit_log.hpp"
#include "core/crypto/crypto.hpp"

#include <chrono>
#include <fstream>
#include <sstream>

namespace aidu::broker {

namespace {

std::string sanitize_field(std::string s) {
    for (char& c : s) {
        if (c == '\n' || c == '\r' || c == '\t' || c == '|') c = ' ';
    }
    return s;
}

uint64_t now_epoch_ms() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

} // namespace

AuditLog::AuditLog(std::filesystem::path log_path)
    : path_(std::move(log_path)),
      last_hash_(std::string(64, '0')) {}

std::string AuditLog::compute_entry_hash(const AuditRecord& r) const {
    std::ostringstream oss;
    oss << r.seq << "|" << r.timestamp_ms << "|" << r.trace_id << "|"
        << r.subject << "|" << r.action << "|" << r.target << "|"
        << (r.allowed ? "1" : "0") << "|" << r.detail << "|" << r.prev_hash;
    auto s = oss.str();
    return crypto::sha256_hex(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(s.data()), s.size()));
}

void AuditLog::load_tail_locked() {
    if (initialized_) return;
    initialized_ = true;
    std::ifstream ifs(path_);
    if (!ifs) return;
    std::string line, last_line;
    uint64_t count = 0;
    while (std::getline(ifs, line)) {
        if (!line.empty()) {
            last_line = line;
            ++count;
        }
    }
    if (!last_line.empty()) {
        auto pos = last_line.rfind('|');
        if (pos != std::string::npos) {
            last_hash_ = last_line.substr(pos + 1);
            next_seq_ = count + 1;
        }
    }
}

bool AuditLog::append(const std::string& trace_id,
                      const std::string& subject,
                      const std::string& action,
                      const std::string& target,
                      bool allowed,
                      const std::string& detail,
                      std::string& out_entry_hash) {
    std::lock_guard lk(mu_);
    load_tail_locked();
    std::error_code ec;
    if (!path_.parent_path().empty()) {
        std::filesystem::create_directories(path_.parent_path(), ec);
    }

    AuditRecord rec;
    rec.seq = next_seq_++;
    rec.timestamp_ms = now_epoch_ms();
    rec.trace_id = sanitize_field(trace_id);
    rec.subject = sanitize_field(subject);
    rec.action = sanitize_field(action);
    rec.target = sanitize_field(target);
    rec.allowed = allowed;
    rec.detail = sanitize_field(detail);
    rec.prev_hash = last_hash_;
    rec.entry_hash = compute_entry_hash(rec);

    std::ofstream ofs(path_, std::ios::app);
    if (!ofs) return false;
    ofs << rec.seq << "|" << rec.timestamp_ms << "|" << rec.trace_id << "|"
        << rec.subject << "|" << rec.action << "|" << rec.target << "|"
        << (rec.allowed ? "1" : "0") << "|" << rec.detail << "|"
        << rec.prev_hash << "|" << rec.entry_hash << "\n";
    ofs.flush();
    if (!ofs.good()) return false;

    last_hash_ = rec.entry_hash;
    out_entry_hash = rec.entry_hash;
    return true;
}

bool AuditLog::verify_chain(size_t& out_count, std::string& err_out) const {
    std::lock_guard lk(mu_);
    out_count = 0;
    std::ifstream ifs(path_);
    if (!ifs) {
        err_out = "audit log not found";
        return false;
    }
    std::string expected_prev(64, '0');
    std::string line;
    while (std::getline(ifs, line)) {
        if (line.empty()) continue;
        std::vector<std::string> parts;
        size_t start = 0;
        while (true) {
            auto pos = line.find('|', start);
            if (pos == std::string::npos) {
                parts.push_back(line.substr(start));
                break;
            }
            parts.push_back(line.substr(start, pos - start));
            start = pos + 1;
        }
        if (parts.size() != 10) {
            err_out = "malformed audit row at seq " + std::to_string(out_count + 1);
            return false;
        }
        AuditRecord rec;
        rec.seq = std::stoull(parts[0]);
        rec.timestamp_ms = std::stoull(parts[1]);
        rec.trace_id = parts[2];
        rec.subject = parts[3];
        rec.action = parts[4];
        rec.target = parts[5];
        rec.allowed = (parts[6] == "1");
        rec.detail = parts[7];
        rec.prev_hash = parts[8];
        rec.entry_hash = parts[9];

        if (rec.prev_hash != expected_prev) {
            err_out = "hash chain break at seq " + std::to_string(rec.seq);
            return false;
        }
        if (compute_entry_hash(rec) != rec.entry_hash) {
            err_out = "entry hash tamper detected at seq " + std::to_string(rec.seq);
            return false;
        }
        expected_prev = rec.entry_hash;
        ++out_count;
    }
    return true;
}

std::string AuditLog::last_hash() const {
    std::lock_guard lk(mu_);
    return last_hash_;
}

} // namespace aidu::broker
