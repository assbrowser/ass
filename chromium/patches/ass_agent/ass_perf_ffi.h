// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.
//
// C ABI declarations for `//ass/crates/ass-perf` (`rust_static_library("ass_perf_rs")`).

#ifndef CHROME_BROWSER_ASS_AGENT_ASS_PERF_FFI_H_
#define CHROME_BROWSER_ASS_AGENT_ASS_PERF_FFI_H_

#ifndef __cplusplus
#include <stdbool.h>
#endif
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#include <string_view>

#include "base/memory/raw_ptr_exclusion.h"

extern "C" {
#endif

// Frees a byte buffer previously allocated by any `ass_perf_*` FFI call.
void ass_perf_bytes_free(uint8_t* ptr, size_t len);

// Evaluates an HTTP(S) request against the compiled Rust Shield engine.
// Returns:
//   0 = allow unchanged
//   1 = block tracker/ad
//   2 = rewrite URL with stripped tracking params into `out_cleaned_ptr`/`out_cleaned_len`
uint8_t ass_perf_shield_evaluate(const char* url_ptr,
                                 size_t url_len,
                                 const char* first_party_host_ptr,
                                 size_t first_party_host_len,
                                 uint8_t resource_type,
                                 uint8_t level,
                                 bool strip_tracking,
                                 uint8_t** out_cleaned_ptr,
                                 size_t* out_cleaned_len);

// Returns true if `host` matches any newline-separated pattern in `allowlist_lines`.
bool ass_perf_shield_is_allowlisted(const char* host_ptr,
                                    size_t host_len,
                                    const char* allowlist_lines_ptr,
                                    size_t allowlist_lines_len);

// Strips tracking query parameters via `navigation::clean_url`.
// Returns true and writes cleaned UTF-8 URL to `out_ptr`/`out_len` only when
// tracking parameters were removed; otherwise returns false.
bool ass_perf_clean_url(const char* url_ptr,
                        size_t url_len,
                        uint8_t** out_ptr,
                        size_t* out_len);

// Returns total compiled Shield rule count.
size_t ass_perf_shield_rule_count(void);

// Parses untrusted browser JSON exports (`chrome`, `dia`, `brave`, `edge`,
// `arc`, `arc_sidebar`, `zen`, `ass_bundle`) and emits `AssImportResult` JSON.
// Returns 0 on success or a negative error code on failure.
int32_t ass_perf_import_parse_json(const char* browser_ptr,
                                   size_t browser_len,
                                   const char* json_ptr,
                                   size_t json_len,
                                   uint8_t** out_json_ptr,
                                   size_t* out_json_len);

// Parses Netscape / Safari HTML bookmark exports into `AssImportResult` JSON.
// Returns 0 on success or a negative error code on failure.
int32_t ass_perf_import_parse_html(const char* html_ptr,
                                   size_t html_len,
                                   uint8_t** out_json_ptr,
                                   size_t* out_json_len);

// Parses XML Safari `Bookmarks.plist` exports into `AssImportResult` JSON.
// Returns 0 on success or a negative error code on failure.
int32_t ass_perf_import_parse_safari_xml(const char* xml_ptr,
                                         size_t xml_len,
                                         uint8_t** out_json_ptr,
                                         size_t* out_json_len);

// Ranks search candidates (`SearchCandidate[]`) in Rust and emits sorted
// `{id, kind, score, match_ranges}[]` JSON. Returns 0 on success or < 0 on error.
int32_t ass_perf_search_rank(const char* query_ptr,
                             size_t query_len,
                             const char* candidates_json_ptr,
                             size_t candidates_json_len,
                             const char* active_space_ptr,
                             size_t active_space_len,
                             size_t limit,
                             uint8_t** out_json_ptr,
                             size_t* out_json_len);

// Resolves a local `!bang` query (`!gh rust`, `rust !rs`) with zero network calls.
bool ass_perf_resolve_bang(const char* query_ptr,
                           size_t query_len,
                           uint8_t** out_url_ptr,
                           size_t* out_url_len);

// Routes an HTTP(S) URL against Air Traffic Control JSON rules (`[{pattern,spaceId,enabled?}]`).
// Returns true and writes matched `spaceId` into `out_space_ptr`/`out_space_len` when matched.
bool ass_perf_route_space(const char* url_ptr,
                          size_t url_len,
                          const char* rules_json_ptr,
                          size_t rules_json_len,
                          uint8_t** out_space_ptr,
                          size_t* out_space_len);

bool ass_perf_plan_sleep(const char* tabs_json_ptr,
                         size_t tabs_json_len,
                         uint64_t now_ms,
                         uint8_t policy,
                         uint8_t pressure,
                         uint64_t target_rss_mb,
                         uint8_t** out_json_ptr,
                         size_t* out_json_len);

#ifdef __cplusplus
}  // extern "C"

namespace ass_perf {

// RAII wrapper for heap buffers returned by `ass_perf_*` C ABI functions.
class ScopedRustBytes {
 public:
  ScopedRustBytes() = default;
  ScopedRustBytes(uint8_t* ptr, size_t len) : ptr_(ptr), len_(len) {}
  ScopedRustBytes(const ScopedRustBytes&) = delete;
  ScopedRustBytes& operator=(const ScopedRustBytes&) = delete;
  ScopedRustBytes(ScopedRustBytes&& other) noexcept
      : ptr_(other.ptr_), len_(other.len_) {
    other.ptr_ = nullptr;
    other.len_ = 0;
  }
  ScopedRustBytes& operator=(ScopedRustBytes&& other) noexcept {
    if (this != &other) {
      reset();
      ptr_ = other.ptr_;
      len_ = other.len_;
      other.ptr_ = nullptr;
      other.len_ = 0;
    }
    return *this;
  }
  ~ScopedRustBytes() { reset(); }

  void reset() {
    if (ptr_) {
      ass_perf_bytes_free(ptr_, len_);
      ptr_ = nullptr;
      len_ = 0;
    }
  }

  uint8_t** out_ptr() {
    reset();
    return &ptr_;
  }
  size_t* out_len() { return &len_; }

  bool empty() const { return !ptr_ || len_ == 0; }
  std::string_view as_string_view() const {
    if (!ptr_ || len_ == 0) {
      return std::string_view();
    }
    return std::string_view(reinterpret_cast<const char*>(ptr_), len_);
  }

 private:
  // Foreign Rust Box<[u8]> allocation freed via `ass_perf_bytes_free`.
  RAW_PTR_EXCLUSION uint8_t* ptr_ = nullptr;
  size_t len_ = 0;
};

}  // namespace ass_perf
#endif  // __cplusplus

#endif  // CHROME_BROWSER_ASS_AGENT_ASS_PERF_FFI_H_
