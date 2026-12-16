// test_support.h: helpers for the unit tests (host only; heap is fine here).
//
// JsonDoc re-parses encoder output so tests can check each field's VALUE.
// The Python schema check (validate_packets.py) separately checks the
// STRUCTURE. Together they make the round trip:
// struct -> JSON -> parsed back -> compared with the original.
#pragma once

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#define JSMN_STATIC
#define JSMN_STRICT
#include "jsmn.h"

namespace ovtest {

class JsonDoc {
public:
    explicit JsonDoc(std::string js) : js_(std::move(js)), tok_(512) {
        jsmn_parser p;
        jsmn_init(&p);
        count_ = jsmn_parse(&p, js_.c_str(), js_.size(), tok_.data(),
                            static_cast<unsigned>(tok_.size()));
        ok_ = count_ > 0 && tok_[0].type == JSMN_OBJECT;
    }

    bool ok() const { return ok_; }
    bool has(const char* key) const { return find(0, key) >= 0; }

    // Top-level keys, in document order.
    std::vector<std::string> keys() const { return keys_of(0); }

    std::string str(const char* key) const {
        const int v = must_find(key);
        if (v < 0 || tok_[v].type != JSMN_STRING) {
            ADD_FAILURE() << key << " is not a string";
            return {};
        }
        return text(v);
    }
    double num(const char* key) const {
        const int v = must_find(key);
        return v < 0 ? 0.0 : std::strtod(text(v).c_str(), nullptr);
    }
    bool boolean(const char* key) const {
        const int v = must_find(key);
        const std::string t = v < 0 ? "" : text(v);
        EXPECT_TRUE(t == "true" || t == "false") << key << " is not a bool: " << t;
        return t == "true";
    }
    bool is_null(const char* key) const {
        const int v = must_find(key);
        return v >= 0 && text(v) == "null";
    }
    std::vector<std::string> str_array(const char* key) const {
        std::vector<std::string> out;
        const int v = must_find(key);
        if (v < 0 || tok_[v].type != JSMN_ARRAY) return out;
        int i = v + 1;
        for (int k = 0; k < tok_[v].size; ++k) {
            out.push_back(text(i));
            i = skip(i);
        }
        return out;
    }
    // Members of a nested object: key -> raw value text (strings unquoted).
    std::map<std::string, std::string> object(const char* key) const {
        std::map<std::string, std::string> out;
        const int v = must_find(key);
        if (v < 0 || tok_[v].type != JSMN_OBJECT) return out;
        int i = v + 1;
        for (int k = 0; k < tok_[v].size; ++k) {
            out[text(i)] = text(i + 1);
            i = skip(i + 1);
        }
        return out;
    }

private:
    int skip(int i) const {
        int pending = 1;
        while (pending > 0 && i < count_) {
            pending += tok_[i].size - 1;
            ++i;
        }
        return i;
    }
    std::string text(int i) const {
        return js_.substr(static_cast<size_t>(tok_[i].start),
                          static_cast<size_t>(tok_[i].end - tok_[i].start));
    }
    int find(int obj, const char* key) const {
        if (!ok_) return -1;
        int i = obj + 1;
        for (int k = 0; k < tok_[obj].size; ++k) {
            if (text(i) == key) return i + 1;
            i = skip(i + 1);
        }
        return -1;
    }
    int must_find(const char* key) const {
        const int v = find(0, key);
        if (v < 0) ADD_FAILURE() << "missing key: " << key;
        return v;
    }
    std::vector<std::string> keys_of(int obj) const {
        std::vector<std::string> out;
        if (!ok_) return out;
        int i = obj + 1;
        for (int k = 0; k < tok_[obj].size; ++k) {
            out.push_back(text(i));
            i = skip(i + 1);
        }
        return out;
    }

    std::string js_;
    std::vector<jsmntok_t> tok_;
    int count_ = 0;
    bool ok_ = false;
};

// Read tests/unit/fixtures/<name>.
inline std::string load_fixture(const std::string& name) {
    std::ifstream f(std::string(OV_FIXTURE_DIR) + "/" + name, std::ios::binary);
    EXPECT_TRUE(f.good()) << "missing fixture " << name;
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// Save an encoded packet to <build>/encoded/<name>.json. After the C++ tests,
// ctest runs validate_packets.py over that folder to check every file against
// interfaces/*.schema.json (the Phase 1 "done when").
inline void dump_encoded(const std::string& name, const char* buf, size_t len) {
    std::filesystem::create_directories(OV_ENCODED_DIR);
    std::ofstream f(std::string(OV_ENCODED_DIR) + "/" + name + ".json", std::ios::binary);
    f.write(buf, static_cast<std::streamsize>(len));
    ASSERT_TRUE(f.good()) << "could not write " << name;
}

}  // namespace ovtest
