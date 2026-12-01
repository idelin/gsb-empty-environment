#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace pg_guard {

constexpr uint32_t kStartupProtocolVersion = 0x00030000U;
constexpr uint32_t kSslRequestCode = 80877103U;       // 0x04D2162F
constexpr uint32_t kGssEncRequestCode = 80877104U;    // 0x04D21630
constexpr uint32_t kCancelRequestCode = 80877102U;    // 0x04D2162E

enum class Direction : uint8_t {
  ClientToServer,
  ServerToClient,
};

enum class WireMode : uint8_t {
  Startup,
  Regular,
};

enum class ReadStatus : uint8_t {
  Ready,
  NeedMore,
  Malformed,
};

enum class Phase : uint8_t {
  Initial,
  AwaitingSslResponse,
  AwaitingGssResponse,
  AwaitingStartup,
  Authenticating,
  AwaitingReadyForQuery,
  Ready,
  Cancelled,
  Failed,
};

enum class IssueCode : uint16_t {
  None = 0,
  InvalidFrameLength,
  InvalidStartupCode,
  MalformedStartupMessage,
  UnexpectedClientBytesBeforeSecurityResponse,
  InvalidSecurityResponseByte,
  TlsRequiredButNotNegotiated,
  WeakAuthenticationCleartext,
  WeakAuthenticationMd5,
  UnsupportedAuthenticationMethod,
  UnsupportedSaslMechanism,
  SaslMechanismSelectionMismatch,
  SaslChannelBindingMissing,
  SaslChannelBindingMismatch,
  UnauthenticatedClientMessage,
  DuplicateStartupMessage,
  MultipleSqlStatements,
  SqlLexicalError,
  ForbiddenSqlCommand,
  InvalidParseMessage,
  UnknownPreparedStatement,
  PreparedStatementTenantMismatch,
  InvalidBindMessage,
  ParameterCountMismatch,
  FormatCodeMismatch,
  UnknownPortal,
  PortalTenantMismatch,
  InvalidExecuteMessage,
  InvalidCloseMessage,
  UnexpectedCopyData,
  ProtocolStateViolation,
  InvalidClientFrame,
  SessionBlocked,
};

struct Issue {
  IssueCode code = IssueCode::None;
  std::string message;
  std::string detail;
  size_t offset = 0;
};

struct FeedResult {
  bool accepted = true;
  bool needs_more = false;
  Issue issue;

  bool ok() const noexcept { return accepted && issue.code == IssueCode::None; }
};

struct AuthenticationPolicy {
  bool reject_cleartext_password = true;
  bool reject_md5_password = true;
  bool reject_unsupported_authentication = true;
  std::vector<std::string> allowed_sasl_mechanisms{
      "SCRAM-SHA-256",
      "SCRAM-SHA-256-PLUS",
  };
  bool require_tls = false;
  bool verify_scram_plus_channel_binding = true;
};

struct SqlPolicy {
  bool reject_multiple_statements = true;
  bool block_copy_from_program = true;
  bool block_alter_role = true;
  bool block_set_role = true;
  bool block_other_role_management = true;
};

struct ExtendedQueryPolicy {
  bool enforce_parameter_consistency = true;
  bool enforce_tenant_isolation = true;
};

struct Policy {
  AuthenticationPolicy authentication;
  SqlPolicy sql;
  ExtendedQueryPolicy extended_query;
  bool allow_gssenc_request = true;
};

struct TlsChannelBinding {
  bool tls_active = false;
  std::vector<uint8_t> server_end_point_sha256;
};

struct StartupRequest {
  enum class Kind : uint8_t {
    Unknown,
    StartupMessage,
    SslRequest,
    GssEncRequest,
    CancelRequest,
  };

  Kind kind = Kind::Unknown;
  uint32_t code = 0;
  uint32_t protocol_version = 0;
  std::map<std::string, std::string> parameters;
  uint32_t cancel_pid = 0;
  uint32_t cancel_secret = 0;
};

struct Frame {
  WireMode mode = WireMode::Regular;
  char type = '\0';
  uint32_t declared_length = 0;
  std::vector<uint8_t> payload;
  size_t wire_size = 0;
  uint32_t startup_code = 0;
};

struct SqlStatement {
  std::string text;
  size_t start_offset = 0;
  size_t end_offset = 0;
  std::string command;
  bool forbidden = false;
  IssueCode forbidden_code = IssueCode::None;
  std::string forbidden_reason;
  std::vector<size_t> parameter_indices;
  size_t max_parameter_index = 0;
};

struct SqlReport {
  bool accepted = true;
  Issue issue;
  std::vector<SqlStatement> statements;
  size_t parameter_count = 0;
};

class WireReader {
 public:
  explicit WireReader(WireMode mode = WireMode::Regular);

  void set_mode(WireMode mode) noexcept;
  WireMode mode() const noexcept;
  void append(const uint8_t* data, size_t size);
  void append(const std::vector<uint8_t>& data);
  ReadStatus next_frame(Frame& frame, Issue& issue);
  size_t buffered_bytes() const noexcept;
  void clear() noexcept;

 private:
  void compact();

  WireMode mode_;
  std::vector<uint8_t> buffer_;
  size_t position_ = 0;
};

uint32_t read_big_endian_u32(const uint8_t* data);
void write_big_endian_u32(std::vector<uint8_t>& out, uint32_t value);
const char* issue_code_name(IssueCode code) noexcept;
const char* phase_name(Phase phase) noexcept;
std::string frame_type_name(char type) noexcept;

bool parse_startup_request(const Frame& frame, StartupRequest& request, Issue& issue);

SqlReport inspect_sql(const std::string& sql, const Policy& policy);

class GuardSession {
 public:
  explicit GuardSession(Policy policy = Policy{});

  FeedResult feed_client(const uint8_t* data, size_t size);
  FeedResult feed_client(const std::vector<uint8_t>& data);
  FeedResult feed_server(const uint8_t* data, size_t size);
  FeedResult feed_server(const std::vector<uint8_t>& data);

  void set_tenant(std::string tenant);
  const std::string& tenant() const noexcept;
  void set_tls_channel_binding(TlsChannelBinding binding);
  void notify_tls_established(std::vector<uint8_t> server_end_point_sha256 = {});
  void notify_tls_negotiation_failed();

  Phase phase() const noexcept;
  bool blocked() const noexcept;
  const Issue& last_issue() const noexcept;
  const StartupRequest& startup_request() const noexcept;
  bool authentication_ok() const noexcept;
  bool ready_for_query() const noexcept;
  size_t prepared_statement_count() const noexcept;
  size_t portal_count() const noexcept;
  bool has_prepared_statement(const std::string& name) const;
  bool has_portal(const std::string& name) const;

 private:
  struct PreparedStatement {
    std::string name;
    std::string sql;
    std::string tenant;
    uint16_t declared_parameter_types = 0;
    std::vector<uint32_t> parameter_oids;
    size_t sql_parameter_count = 0;
    bool validated_sql = false;
  };

  struct Portal {
    std::string name;
    std::string prepared_statement_name;
    std::string tenant;
    uint16_t parameter_value_count = 0;
    std::vector<int16_t> parameter_formats;
    std::vector<int16_t> result_formats;
    bool executed = false;
  };

  FeedResult reject(Issue issue);
  FeedResult reject(IssueCode code, std::string message, size_t offset = 0);
  bool ensure_not_blocked(FeedResult& result);
  void fail_closed(Issue issue);

  bool handle_client_frame(Frame& frame);
  bool handle_server_frame(Frame& frame);
  bool handle_ssl_response(const uint8_t* data, size_t size);
  bool handle_gss_response(const uint8_t* data, size_t size);
  bool handle_startup_frame(Frame& frame);
  bool handle_regular_client_frame(Frame& frame);
  bool handle_authentication(const Frame& frame);
  bool handle_ready_for_query(const Frame& frame);
  bool handle_client_password(const Frame& frame);
  bool handle_query(const Frame& frame);
  bool handle_parse(const Frame& frame);
  bool handle_bind(const Frame& frame);
  bool handle_execute(const Frame& frame);
  bool handle_close(const Frame& frame);
  bool handle_sync(const Frame& frame);
  bool handle_copy_data(const Frame& frame);

  bool validate_sasl_offer(const std::vector<uint8_t>& payload);
  bool validate_sasl_client_initial(const std::vector<uint8_t>& payload);
  bool validate_scram_channel_binding(const std::string& mechanism,
                                     const std::vector<uint8_t>& initial_response);
  bool validate_sql_text(const std::string& sql, SqlReport* report = nullptr);
  std::string payload_c_string(const std::vector<uint8_t>& payload, size_t& offset,
                               Issue& issue, IssueCode code) const;

  Policy policy_;
  WireReader client_reader_;
  WireReader server_reader_;
  TlsChannelBinding tls_binding_;
  std::string tenant_ = "default";

  Phase phase_ = Phase::Initial;
  bool blocked_ = false;
  Issue last_issue_;
  StartupRequest startup_;

  bool authentication_ok_ = false;
  bool ready_for_query_ = false;
  bool server_authentication_seen_ = false;
  bool copy_in_active_ = false;
  bool copy_out_active_ = false;
  bool client_terminated_ = false;

  std::vector<std::string> server_sasl_mechanisms_;
  std::string selected_sasl_mechanism_;
  std::string sasl_gs2_flag_;

  std::map<std::string, PreparedStatement> prepared_statements_;
  std::map<std::string, Portal> portals_;
};

}  // namespace pg_guard
