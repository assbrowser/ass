// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.
//
// C ABI declarations for `//ass/crates/ass-agent` (`rust_static_library("ass_agent_rs")`).

#ifndef CHROME_BROWSER_ASS_AGENT_ASS_AGENT_FFI_H_
#define CHROME_BROWSER_ASS_AGENT_ASS_AGENT_FFI_H_

#ifndef __cplusplus
#include <stdbool.h>
#endif
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#include <string>
#include <string_view>

#include "base/memory/raw_ptr_exclusion.h"

extern "C" {
#endif

struct AssAgentSession;

// Frees a byte buffer previously allocated by any `ass_agent_*` FFI call.
void ass_agent_bytes_free(uint8_t* ptr, size_t len);

// Allocates and frees per-connection MCP protocol sessions.
AssAgentSession* ass_agent_session_new(void);
void ass_agent_session_free(AssAgentSession* session);

// Steps one JSON-RPC 2.0 line through `crates/ass-agent` and outputs a JSON
// action envelope (`nothing` | `reply` | `initialized` | `call` | `refused` | `end`).
int32_t ass_agent_session_step(AssAgentSession* session,
                               const char* line_ptr,
                               size_t line_len,
                               uint8_t** out_json_ptr,
                               size_t* out_json_len);

// Formats MCP JSON-RPC tool replies via `crates/ass-agent::protocol`.
int32_t ass_agent_format_ok(const char* id_json_ptr,
                            size_t id_json_len,
                            const char* value_json_ptr,
                            size_t value_json_len,
                            uint8_t** out_ptr,
                            size_t* out_len);

int32_t ass_agent_format_ok_image(const char* id_json_ptr,
                                  size_t id_json_len,
                                  const char* data_ptr,
                                  size_t data_len,
                                  const char* mime_ptr,
                                  size_t mime_len,
                                  const char* meta_json_ptr,
                                  size_t meta_json_len,
                                  uint8_t** out_ptr,
                                  size_t* out_len);

int32_t ass_agent_format_failed(const char* id_json_ptr,
                                size_t id_json_len,
                                const char* error_ptr,
                                size_t error_len,
                                uint8_t** out_ptr,
                                size_t* out_len);

// URL validation & loopback checks matching `crates/ass-agent`.
bool ass_agent_validate_web_url(const char* raw_ptr,
                                size_t raw_len,
                                uint8_t** out_canonical_ptr,
                                size_t* out_canonical_len);

bool ass_agent_is_loopback_url(const char* raw_ptr, size_t raw_len);

// Extracts backendDOMNodeIds requiring `DOM.describeNode` security classification.
int32_t ass_agent_ax_fields_to_classify(const char* ax_json_ptr,
                                        size_t ax_json_len,
                                        uint8_t** out_ids_json_ptr,
                                        size_t* out_ids_json_len);

// Builds a redacted accessibility outline + fail-closed element guard map.
int32_t ass_agent_build_snapshot_ex(const char* address_ptr,
                                    size_t address_len,
                                    const char* title_ptr,
                                    size_t title_len,
                                    const char* ax_json_ptr,
                                    size_t ax_json_len,
                                    const char* described_nodes_json_ptr,
                                    size_t described_nodes_json_len,
                                    bool interactive,
                                    uint8_t** out_json_ptr,
                                    size_t* out_json_len);

int32_t ass_agent_diff_snapshots(const char* prev_ptr,
                                 size_t prev_len,
                                 const char* curr_ptr,
                                 size_t curr_len,
                                 uint8_t** out_json_ptr,
                                 size_t* out_json_len);

// Classifies a hit-tested `DOM.describeNode` JSON object for `tab_click`.
// Returns true and writes the fixed MCP refusal text when click must be refused.
bool ass_agent_classify_hit_node(const char* node_json_ptr,
                                 size_t node_json_len,
                                 uint8_t** out_refusal_ptr,
                                 size_t* out_refusal_len);

// Computes an in-viewport click coordinate from `DOM.getContentQuads` JSON.
bool ass_agent_compute_click_point(const char* quads_json_ptr,
                                   size_t quads_json_len,
                                   double width,
                                   double height,
                                   double* out_x,
                                   double* out_y);

// Character-boundary UTF-8 pagination (`snapshot::piece`).
int32_t ass_agent_paginate_text(const char* text_ptr,
                                size_t text_len,
                                size_t start,
                                size_t max,
                                uint8_t** out_json_ptr,
                                size_t* out_json_len);

// Filters, caps, and secret-redacts console & network DevTools buffers.
int32_t ass_agent_sanitize_console(const char* entries_json_ptr,
                                   size_t entries_json_len,
                                   const char* level_ptr,
                                   size_t level_len,
                                   size_t limit,
                                   uint8_t** out_json_ptr,
                                   size_t* out_json_len);

int32_t ass_agent_sanitize_network(const char* entries_json_ptr,
                                   size_t entries_json_len,
                                   size_t limit,
                                   bool failed_only,
                                   uint8_t** out_json_ptr,
                                   size_t* out_json_len);

// Consequential action detection, domain allowlist matching, and invisible
// Unicode prompt-injection stripping.
bool ass_agent_check_consequential(const char* role_ptr,
                                   size_t role_len,
                                   const char* name_ptr,
                                   size_t name_len,
                                   const char* url_ptr,
                                   size_t url_len,
                                   uint8_t** out_reason_ptr,
                                   size_t* out_reason_len);

bool ass_agent_host_matches_allowlist(const char* url_ptr,
                                      size_t url_len,
                                      const char* rules_ptr,
                                      size_t rules_len);

int32_t ass_agent_strip_invisible(const char* text_ptr,
                                  size_t text_len,
                                  uint8_t** out_ptr,
                                  size_t* out_len);

// Validates and normalizes a zero-token replay recipe JSON string, returning
// sanitized JSON `{ok, version, id, title, space, domain, step_count,
// estimated_tokens_saved, steps}`. Returns 0 on success.
int32_t ass_agent_parse_recipe(const char* recipe_json_ptr,
                               size_t recipe_json_len,
                               uint8_t** out_json_ptr,
                               size_t* out_json_len);

// Resolves a semantic `(role, name)` target inside a redacted snapshot outline
// to a `@eN` alias. Returns 0 and writes `@eN` on match, 1 on no match, or <0 on error.
int32_t ass_agent_resolve_semantic_ref(const char* outline_ptr,
                                       size_t outline_len,
                                       const char* role_ptr,
                                       size_t role_len,
                                       const char* name_ptr,
                                       size_t name_len,
                                       uint8_t** out_ref_ptr,
                                       size_t* out_ref_len);

#ifdef __cplusplus
}  // extern "C"

namespace ass_agent {

// RAII wrapper for heap buffers returned by `ass_agent_*` C ABI functions.
class ScopedAgentBytes {
 public:
  ScopedAgentBytes() = default;
  ScopedAgentBytes(uint8_t* ptr, size_t len) : ptr_(ptr), len_(len) {}
  ScopedAgentBytes(const ScopedAgentBytes&) = delete;
  ScopedAgentBytes& operator=(const ScopedAgentBytes&) = delete;
  ScopedAgentBytes(ScopedAgentBytes&& other) noexcept
      : ptr_(other.ptr_), len_(other.len_) {
    other.ptr_ = nullptr;
    other.len_ = 0;
  }
  ScopedAgentBytes& operator=(ScopedAgentBytes&& other) noexcept {
    if (this != &other) {
      reset();
      ptr_ = other.ptr_;
      len_ = other.len_;
      other.ptr_ = nullptr;
      other.len_ = 0;
    }
    return *this;
  }
  ~ScopedAgentBytes() { reset(); }

  void reset() {
    if (ptr_) {
      ass_agent_bytes_free(ptr_, len_);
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
  std::string to_string() const { return std::string(as_string_view()); }

 private:
  RAW_PTR_EXCLUSION uint8_t* ptr_ = nullptr;
  size_t len_ = 0;
};

struct SessionDeleter {
  void operator()(AssAgentSession* session) const {
    if (session) {
      ass_agent_session_free(session);
    }
  }
};

}  // namespace ass_agent
#endif  // __cplusplus

#endif  // CHROME_BROWSER_ASS_AGENT_ASS_AGENT_FFI_H_
