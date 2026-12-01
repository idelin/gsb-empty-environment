#include "pg_guard/pg_guard.hpp"

#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace pg_guard;

namespace {

int g_checks = 0;
int g_failures = 0;

#define PG_CHECK(condition)                                                                      \
  do {                                                                                           \
    ++g_checks;                                                                                  \
    if (!(condition)) {                                                                         \
      ++g_failures;                                                                             \
      std::cerr << "CHECK failed: " #condition " at " << __FILE__ << ':' << __LINE__ << '\n';   \
    }                                                                                            \
  } while (0)

#define PG_CHECK_CODE(result, expected_code)                                                    \
  do {                                                                                           \
    const FeedResult& pg_result = (result);                                                     \
    PG_CHECK(!pg_result.ok());                                                                   \
    PG_CHECK(pg_result.issue.code == (expected_code));                                           \
    if (pg_result.issue.code != (expected_code)) {                                               \
      std::cerr << "  expected " << issue_code_name(expected_code) << ", got "                  \
                << issue_code_name(pg_result.issue.code) << ": " << pg_result.issue.message     \
                << '\n';                                                                         \
    }                                                                                            \
  } while (0)

using Bytes = std::vector<uint8_t>;

Bytes bytes_from_string(const std::string& value) {
  return Bytes(value.begin(), value.end());
}

Bytes c_string(const std::string& value) {
  Bytes result = bytes_from_string(value);
  result.push_back(0U);
  return result;
}

void append_u16(Bytes& out, uint16_t value) {
  out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFU));
  out.push_back(static_cast<uint8_t>(value & 0xFFU));
}

void append_u32(Bytes& out, uint32_t value) {
  out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFU));
  out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFU));
  out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFU));
  out.push_back(static_cast<uint8_t>(value & 0xFFU));
}

Bytes u32_be(uint32_t value) {
  Bytes result;
  append_u32(result, value);
  return result;
}

Bytes concat_bytes(Bytes left, const Bytes& right) {
  left.insert(left.end(), right.begin(), right.end());
  return left;
}

Bytes regular_frame(char type, const Bytes& payload) {
  Bytes frame;
  frame.push_back(static_cast<uint8_t>(type));
  append_u32(frame, static_cast<uint32_t>(4U + payload.size()));
  frame.insert(frame.end(), payload.begin(), payload.end());
  return frame;
}

Bytes startup_frame(const Bytes& body_after_length) {
  Bytes frame = u32_be(static_cast<uint32_t>(4U + body_after_length.size()));
  frame.insert(frame.end(), body_after_length.begin(), body_after_length.end());
  return frame;
}

Bytes startup_message(const std::map<std::string, std::string>& parameters) {
  Bytes body = u32_be(kStartupProtocolVersion);
  for (const auto& [key, value] : parameters) {
    const Bytes key_bytes = c_string(key);
    const Bytes value_bytes = c_string(value);
    body.insert(body.end(), key_bytes.begin(), key_bytes.end());
    body.insert(body.end(), value_bytes.begin(), value_bytes.end());
  }
  body.push_back(0U);
  return startup_frame(body);
}

Bytes startup_message() {
  return startup_message(std::map<std::string, std::string>{
      {"user", "alice"}, {"database", "app"}});
}

Bytes ssl_request() { return startup_frame(u32_be(kSslRequestCode)); }
Bytes gssenc_request() { return startup_frame(u32_be(kGssEncRequestCode)); }

Bytes cancel_request(uint32_t pid, uint32_t secret) {
  Bytes body = u32_be(kCancelRequestCode);
  const Bytes pid_bytes = u32_be(pid);
  const Bytes secret_bytes = u32_be(secret);
  body.insert(body.end(), pid_bytes.begin(), pid_bytes.end());
  body.insert(body.end(), secret_bytes.begin(), secret_bytes.end());
  return startup_frame(body);
}

Bytes authentication_frame(uint32_t auth_type, const Bytes& extra = {}) {
  Bytes payload = u32_be(auth_type);
  payload.insert(payload.end(), extra.begin(), extra.end());
  return regular_frame('R', payload);
}

Bytes ready_for_query(char status = 'I') {
  return regular_frame('Z', Bytes{static_cast<uint8_t>(status)});
}

Bytes query_frame(const std::string& sql) {
  return regular_frame('Q', c_string(sql));
}

Bytes parse_frame(const std::string& name, const std::string& sql,
                  const std::vector<uint32_t>& parameter_oids = {}) {
  Bytes payload = c_string(name);
  const Bytes sql_bytes = c_string(sql);
  payload.insert(payload.end(), sql_bytes.begin(), sql_bytes.end());
  append_u16(payload, static_cast<uint16_t>(parameter_oids.size()));
  for (uint32_t oid : parameter_oids) {
    append_u32(payload, oid);
  }
  return regular_frame('P', payload);
}

Bytes bind_frame(const std::string& portal, const std::string& statement,
                 const std::vector<int16_t>& parameter_formats,
                 const std::vector<Bytes>& parameter_values,
                 const std::vector<int16_t>& result_formats = {}) {
  Bytes payload = c_string(portal);
  const Bytes statement_bytes = c_string(statement);
  payload.insert(payload.end(), statement_bytes.begin(), statement_bytes.end());

  append_u16(payload, static_cast<uint16_t>(parameter_formats.size()));
  for (int16_t format : parameter_formats) {
    append_u16(payload, static_cast<uint16_t>(format));
  }

  append_u16(payload, static_cast<uint16_t>(parameter_values.size()));
  for (const Bytes& value : parameter_values) {
    append_u32(payload, static_cast<uint32_t>(value.size()));
    payload.insert(payload.end(), value.begin(), value.end());
  }

  append_u16(payload, static_cast<uint16_t>(result_formats.size()));
  for (int16_t format : result_formats) {
    append_u16(payload, static_cast<uint16_t>(format));
  }
  return regular_frame('B', payload);
}

Bytes execute_frame(const std::string& portal, int32_t max_rows = 0) {
  Bytes payload = c_string(portal);
  append_u32(payload, static_cast<uint32_t>(max_rows));
  return regular_frame('E', payload);
}

Bytes close_frame(char object_type, const std::string& name) {
  Bytes payload{static_cast<uint8_t>(object_type)};
  const Bytes name_bytes = c_string(name);
  payload.insert(payload.end(), name_bytes.begin(), name_bytes.end());
  return regular_frame('C', payload);
}

Bytes sync_frame() { return regular_frame('S', {}); }

Bytes password_frame(const Bytes& payload) { return regular_frame('p', payload); }

Bytes sasl_initial_frame(const std::string& mechanism, const std::string& response) {
  Bytes payload = c_string(mechanism);
  append_u32(payload, static_cast<uint32_t>(response.size()));
  const Bytes response_bytes = bytes_from_string(response);
  payload.insert(payload.end(), response_bytes.begin(), response_bytes.end());
  return password_frame(payload);
}

std::string base64_encode(const Bytes& input) {
  static const char alphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string output;
  size_t index = 0;
  while (index + 3U <= input.size()) {
    const uint32_t value =
        (static_cast<uint32_t>(input[index]) << 16) |
        (static_cast<uint32_t>(input[index + 1]) << 8) |
        static_cast<uint32_t>(input[index + 2]);
    output.push_back(alphabet[(value >> 18) & 0x3FU]);
    output.push_back(alphabet[(value >> 12) & 0x3FU]);
    output.push_back(alphabet[(value >> 6) & 0x3FU]);
    output.push_back(alphabet[value & 0x3FU]);
    index += 3;
  }
  if (index < input.size()) {
    uint32_t value = static_cast<uint32_t>(input[index]) << 16;
    if (index + 1U < input.size()) {
      value |= static_cast<uint32_t>(input[index + 1]) << 8;
    }
    output.push_back(alphabet[(value >> 18) & 0x3FU]);
    output.push_back(alphabet[(value >> 12) & 0x3FU]);
    if (index + 1U < input.size()) {
      output.push_back(alphabet[(value >> 6) & 0x3FU]);
    } else {
      output.push_back('=');
    }
    output.push_back('=');
  }
  return output;
}

std::unique_ptr<GuardSession> make_ready_session(Policy policy = Policy{}) {
  auto session = std::make_unique<GuardSession>(std::move(policy));
  PG_CHECK(session->feed_client(startup_message()).ok());

  const Bytes mechanisms =
      concat_bytes(c_string("SCRAM-SHA-256"), c_string("SCRAM-SHA-256-PLUS"));
  PG_CHECK(session->feed_server(authentication_frame(10, mechanisms)).ok());

  const std::string initial_response = "n,,n=alice,r=client-nonce-0001";
  PG_CHECK(session->feed_client(sasl_initial_frame("SCRAM-SHA-256", initial_response)).ok());
  PG_CHECK(session->feed_server(authentication_frame(11, Bytes{1, 2, 3, 4})).ok());

  const std::string final_response = "c=biws,r=client-nonce-0001,p=proof-value";
  PG_CHECK(session->feed_client(password_frame(bytes_from_string(final_response))).ok());
  PG_CHECK(session->feed_server(authentication_frame(12, bytes_from_string("v=server-proof"))).ok());
  PG_CHECK(session->feed_server(authentication_frame(0)).ok());
  PG_CHECK(session->feed_server(ready_for_query('I')).ok());
  PG_CHECK(session->phase() == Phase::Ready);
  PG_CHECK(session->authentication_ok());
  PG_CHECK(session->ready_for_query());
  return session;
}

void test_startup_frame_parsing() {
  WireReader reader(WireMode::Startup);
  const Bytes request = ssl_request();
  reader.append(request);
  Frame frame;
  Issue issue;
  PG_CHECK(reader.next_frame(frame, issue) == ReadStatus::Ready);
  PG_CHECK(frame.mode == WireMode::Startup);
  PG_CHECK(frame.startup_code == kSslRequestCode);
  PG_CHECK(frame.declared_length == 8U);
  PG_CHECK(reader.buffered_bytes() == 0U);

  StartupRequest parsed;
  PG_CHECK(parse_startup_request(frame, parsed, issue));
  PG_CHECK(parsed.kind == StartupRequest::Kind::SslRequest);

  WireReader gss_reader(WireMode::Startup);
  gss_reader.append(gssenc_request());
  Frame gss_frame;
  PG_CHECK(gss_reader.next_frame(gss_frame, issue) == ReadStatus::Ready);
  StartupRequest gss_parsed;
  PG_CHECK(parse_startup_request(gss_frame, gss_parsed, issue));
  PG_CHECK(gss_parsed.kind == StartupRequest::Kind::GssEncRequest);

  WireReader cancel_reader(WireMode::Startup);
  cancel_reader.append(cancel_request(4242, 0x12345678U));
  Frame cancel_frame;
  PG_CHECK(cancel_reader.next_frame(cancel_frame, issue) == ReadStatus::Ready);
  StartupRequest cancel_parsed;
  PG_CHECK(parse_startup_request(cancel_frame, cancel_parsed, issue));
  PG_CHECK(cancel_parsed.kind == StartupRequest::Kind::CancelRequest);
  PG_CHECK(cancel_parsed.cancel_pid == 4242U);
  PG_CHECK(cancel_parsed.cancel_secret == 0x12345678U);

  WireReader startup_reader(WireMode::Startup);
  startup_reader.append(startup_message({{"user", "bob"}, {"database", "tenant_db"}}));
  Frame startup_frame;
  PG_CHECK(startup_reader.next_frame(startup_frame, issue) == ReadStatus::Ready);
  StartupRequest startup_parsed;
  PG_CHECK(parse_startup_request(startup_frame, startup_parsed, issue));
  PG_CHECK(startup_parsed.kind == StartupRequest::Kind::StartupMessage);
  PG_CHECK(startup_parsed.protocol_version == kStartupProtocolVersion);
  PG_CHECK(startup_parsed.parameters.at("user") == "bob");
  PG_CHECK(startup_parsed.parameters.at("database") == "tenant_db");

  const Bytes bad_length = concat_bytes(u32_be(4U), u32_be(kSslRequestCode));
  WireReader bad_reader(WireMode::Startup);
  bad_reader.append(bad_length);
  Frame bad_frame;
  PG_CHECK(bad_reader.next_frame(bad_frame, issue) == ReadStatus::Malformed);
  PG_CHECK(issue.code == IssueCode::InvalidFrameLength);
}

void test_ssl_buffer_injection() {
  {
    GuardSession session;
    Bytes coalesced = ssl_request();
    const Bytes early_query = query_frame("SELECT 1");
    coalesced.insert(coalesced.end(), early_query.begin(), early_query.end());
    const FeedResult result = session.feed_client(coalesced);
    PG_CHECK_CODE(result, IssueCode::UnexpectedClientBytesBeforeSecurityResponse);
    PG_CHECK(session.blocked());
  }

  {
    GuardSession session;
    PG_CHECK(session.feed_client(ssl_request().data(), ssl_request().size()).ok());
    PG_CHECK(session.phase() == Phase::AwaitingSslResponse);
    const FeedResult result = session.feed_client(query_frame("SELECT 1"));
    PG_CHECK_CODE(result, IssueCode::UnexpectedClientBytesBeforeSecurityResponse);
  }

  {
    GuardSession session;
    const Bytes ssl = ssl_request();
    for (size_t i = 0; i < ssl.size(); ++i) {
      const FeedResult part = session.feed_client(ssl.data() + i, 1U);
      PG_CHECK(part.accepted);
    }
    PG_CHECK(session.phase() == Phase::AwaitingSslResponse);
    PG_CHECK(session.feed_server(Bytes{static_cast<uint8_t>('N')}).ok());
    PG_CHECK(session.phase() == Phase::AwaitingStartup);
    PG_CHECK(session.feed_client(startup_message()).ok());
    PG_CHECK(session.phase() == Phase::Authenticating);
  }

  {
    GuardSession session;
    session.feed_client(ssl_request());
    const FeedResult bad_response = session.feed_server(Bytes{static_cast<uint8_t>('X')});
    PG_CHECK_CODE(bad_response, IssueCode::InvalidSecurityResponseByte);
  }
}

void test_authentication_downgrade() {
  {
    GuardSession session;
    PG_CHECK(session.feed_client(startup_message()).ok());
    const FeedResult result = session.feed_server(authentication_frame(3));
    PG_CHECK_CODE(result, IssueCode::WeakAuthenticationCleartext);
  }

  {
    GuardSession session;
    PG_CHECK(session.feed_client(startup_message()).ok());
    const Bytes salt{1U, 2U, 3U, 4U};
    const FeedResult result = session.feed_server(authentication_frame(5, salt));
    PG_CHECK_CODE(result, IssueCode::WeakAuthenticationMd5);
  }

  {
    GuardSession session;
    PG_CHECK(session.feed_client(startup_message()).ok());
    const Bytes mechanisms =
        concat_bytes(c_string("SCRAM-SHA-1"), c_string("SCRAM-SHA-256"));
    const FeedResult result = session.feed_server(authentication_frame(10, mechanisms));
    PG_CHECK_CODE(result, IssueCode::UnsupportedSaslMechanism);
  }

  {
    Policy policy;
    policy.authentication.require_tls = true;
    GuardSession session(policy);
    PG_CHECK(session.feed_client(ssl_request()).ok());
    const FeedResult result = session.feed_server(Bytes{static_cast<uint8_t>('N')});
    PG_CHECK_CODE(result, IssueCode::TlsRequiredButNotNegotiated);
  }
}

void test_sql_lexing_and_smuggling() {
  {
    const SqlReport report = inspect_sql("SELECT 1", Policy{});
    PG_CHECK(report.accepted);
    PG_CHECK(report.statements.size() == 1U);
  }

  {
    const SqlReport report = inspect_sql("SELECT 1; SELECT 2", Policy{});
    PG_CHECK(!report.accepted);
    PG_CHECK(report.issue.code == IssueCode::MultipleSqlStatements);
    PG_CHECK(report.statements.size() == 2U);
  }

  {
    const SqlReport report = inspect_sql("SELECT 'a;b' AS x", Policy{});
    PG_CHECK(report.accepted);
    PG_CHECK(report.statements.size() == 1U);
  }

  {
    const SqlReport report = inspect_sql("SELECT \"a;b\" FROM t", Policy{});
    PG_CHECK(report.accepted);
    PG_CHECK(report.statements.size() == 1U);
  }

  {
    const std::string sql = "SELECT $tag$; SELECT 1; -- fake semicolon\n$tag$";
    const SqlReport report = inspect_sql(sql, Policy{});
    PG_CHECK(report.accepted);
    PG_CHECK(report.statements.size() == 1U);
    PG_CHECK(report.statements.front().text.find("; SELECT 1;") != std::string::npos);
  }

  {
    const std::string sql =
        "SELECT /* outer /* inner; SELECT 2; */ middle; */ 1";
    const SqlReport report = inspect_sql(sql, Policy{});
    PG_CHECK(report.accepted);
    PG_CHECK(report.statements.size() == 1U);
  }

  {
    const std::string sql =
        "SELECT 1 /* outer /* inner; fake; */ middle; */; SELECT 3";
    const SqlReport report = inspect_sql(sql, Policy{});
    PG_CHECK(!report.accepted);
    PG_CHECK(report.issue.code == IssueCode::MultipleSqlStatements);
    PG_CHECK(report.statements.size() == 2U);
    PG_CHECK(report.statements[0].text.find("fake;") != std::string::npos);
    PG_CHECK(report.statements[1].text.find("SELECT 3") != std::string::npos);
  }

  {
    const SqlReport report = inspect_sql("SELECT 1 -- ; SELECT 2\n", Policy{});
    PG_CHECK(report.accepted);
    PG_CHECK(report.statements.size() == 1U);
  }

  {
    const SqlReport report = inspect_sql("SELECT $1 + $2 FROM t", Policy{});
    PG_CHECK(report.accepted);
    PG_CHECK(report.parameter_count == 2U);
    PG_CHECK(report.statements.front().max_parameter_index == 2U);
  }
}

void test_forbidden_sql_commands() {
  const std::vector<std::string> forbidden = {
      "COPY users FROM PROGRAM 'id'",
      "COPY public.a (id) FROM PROGRAM 'curl http://example.invalid/x'",
      "ALTER ROLE app_user WITH LOGIN PASSWORD 'x'",
      "ALTER USER app_user SUPERUSER",
      "SET ROLE app_admin",
      "SET LOCAL ROLE app_admin",
      "SET SESSION AUTHORIZATION 'postgres'",
      "DROP ROLE app_user",
  };
  for (const std::string& sql : forbidden) {
    const SqlReport report = inspect_sql(sql, Policy{});
    PG_CHECK(!report.accepted);
    PG_CHECK(report.issue.code == IssueCode::ForbiddenSqlCommand);
  }

  const std::vector<std::string> allowed = {
      "SELECT * FROM users WHERE name = 'COPY ... FROM PROGRAM'",
      "SELECT /* ALTER ROLE fake */ 1",
      "COPY users (id, name) FROM STDIN",
      "SELECT 'SET ROLE' AS note",
  };
  for (const std::string& sql : allowed) {
    const SqlReport report = inspect_sql(sql, Policy{});
    PG_CHECK(report.accepted);
    if (!report.accepted) {
      std::cerr << "unexpected rejection for: " << sql << " -> "
                << issue_code_name(report.issue.code) << ' ' << report.issue.message << '\n';
    }
  }

  const SqlReport obfuscated = inspect_sql("ALTER/*comment*/ROLE app", Policy{});
  PG_CHECK(!obfuscated.accepted);
  PG_CHECK(obfuscated.issue.code == IssueCode::ForbiddenSqlCommand);
}

void test_unauthenticated_extended_messages() {
  const Bytes messages[] = {
      query_frame("SELECT 1"),
      parse_frame("stmt", "SELECT 1"),
      bind_frame("portal", "stmt", {}, {}),
      execute_frame("portal"),
      regular_frame('d', bytes_from_string("copy-data")),
  };
  const IssueCode expected[] = {
      IssueCode::UnauthenticatedClientMessage,
      IssueCode::UnauthenticatedClientMessage,
      IssueCode::UnauthenticatedClientMessage,
      IssueCode::UnauthenticatedClientMessage,
      IssueCode::UnauthenticatedClientMessage,
  };
  for (size_t i = 0; i < sizeof(messages) / sizeof(messages[0]); ++i) {
    GuardSession session;
    const FeedResult result = session.feed_client(messages[i]);
    PG_CHECK_CODE(result, expected[i]);
  }

  GuardSession parse_execute_session;
  PG_CHECK_CODE(parse_execute_session.feed_client(parse_frame("p", "SELECT $1")),
               IssueCode::UnauthenticatedClientMessage);
  GuardSession execute_only;
  PG_CHECK_CODE(execute_only.feed_client(execute_frame("missing")),
               IssueCode::UnauthenticatedClientMessage);
}

void test_extended_query_state_machine() {
  {
    auto session = make_ready_session();
    const Bytes parse = parse_frame("stmt_one", "SELECT $1::integer");
    PG_CHECK(session->feed_client(parse).ok());
    PG_CHECK(session->has_prepared_statement("stmt_one"));

    const Bytes value = bytes_from_string("42");
    const Bytes bind = bind_frame("portal_one", "stmt_one", {0}, {value}, {0});
    PG_CHECK(session->feed_client(bind).ok());
    PG_CHECK(session->has_portal("portal_one"));

    PG_CHECK(session->feed_client(execute_frame("portal_one", 0)).ok());
    PG_CHECK(session->feed_client(sync_frame()).ok());
    PG_CHECK(session->phase() == Phase::Ready);

    PG_CHECK(session->feed_client(close_frame('P', "portal_one")).ok());
    PG_CHECK(!session->has_portal("portal_one"));
    PG_CHECK(session->feed_client(close_frame('S', "stmt_one")).ok());
    PG_CHECK(!session->has_prepared_statement("stmt_one"));
  }

  {
    auto session = make_ready_session();
    const FeedResult late_password =
        session->feed_client(password_frame(bytes_from_string("c=biws,r=x,p=y")));
    PG_CHECK_CODE(late_password, IssueCode::ProtocolStateViolation);
  }

  {
    auto session = make_ready_session();
    const FeedResult execute_without_bind = session->feed_client(execute_frame("ghost"));
    PG_CHECK_CODE(execute_without_bind, IssueCode::UnknownPortal);
  }

  {
    auto session = make_ready_session();
    const FeedResult bind_unknown =
        session->feed_client(bind_frame("p", "missing_stmt", {}, {}));
    PG_CHECK_CODE(bind_unknown, IssueCode::UnknownPreparedStatement);
  }

  {
    auto session = make_ready_session();
    PG_CHECK(session->feed_client(parse_frame("two_params", "SELECT $1 + $2")).ok());
    const Bytes value = bytes_from_string("1");
    const FeedResult mismatch =
        session->feed_client(bind_frame("p", "two_params", {0}, {value}));
    PG_CHECK_CODE(mismatch, IssueCode::ParameterCountMismatch);
  }

  {
    auto session = make_ready_session();
    PG_CHECK(session->feed_client(parse_frame("one_param", "SELECT $1")).ok());
    const Bytes value = bytes_from_string("1");
    const FeedResult format_mismatch =
        session->feed_client(bind_frame("p", "one_param", {0, 0}, {value}));
    PG_CHECK_CODE(format_mismatch, IssueCode::FormatCodeMismatch);
  }

  {
    auto session = make_ready_session();
    const FeedResult bad_parse =
        session->feed_client(parse_frame("typed", "SELECT 1", {23U}));
    PG_CHECK_CODE(bad_parse, IssueCode::ParameterCountMismatch);
  }

  {
    auto session = make_ready_session();
    PG_CHECK(session->feed_client(parse_frame("safe_query", "SELECT 1")).ok());
    const FeedResult smuggled_parse =
        session->feed_client(parse_frame("evil", "SELECT 1; DROP TABLE users"));
    PG_CHECK_CODE(smuggled_parse, IssueCode::MultipleSqlStatements);
  }

}

void test_copy_data_gate() {
  auto session = make_ready_session();
  PG_CHECK(session->feed_client(query_frame("COPY t FROM STDIN")).ok());
  PG_CHECK(session->feed_server(regular_frame('G', Bytes{0U})).ok());
  PG_CHECK(session->feed_client(regular_frame('d', bytes_from_string("1\tnote\n"))).ok());
  PG_CHECK(session->feed_client(regular_frame('c', {})).ok());

  auto no_copy = make_ready_session();
  const FeedResult unexpected = no_copy->feed_client(regular_frame('d', bytes_from_string("x")));
  PG_CHECK_CODE(unexpected, IssueCode::UnexpectedCopyData);
}

void test_tenant_isolation() {
  auto session = make_ready_session();
  session->set_tenant("tenant-a");
  PG_CHECK(session->feed_client(parse_frame("shared_stmt", "SELECT 1")).ok());
  PG_CHECK(session->has_prepared_statement("shared_stmt"));

  session->set_tenant("tenant-b");
  const FeedResult cross_bind =
      session->feed_client(bind_frame("cross_portal", "shared_stmt", {}, {}));
  PG_CHECK_CODE(cross_bind, IssueCode::PreparedStatementTenantMismatch);

  auto same_tenant = make_ready_session();
  same_tenant->set_tenant("tenant-a");
  PG_CHECK(same_tenant->feed_client(parse_frame("shared_stmt", "SELECT 1")).ok());
  PG_CHECK(same_tenant->feed_client(bind_frame("shared_portal", "shared_stmt", {}, {})).ok());
  PG_CHECK(same_tenant->feed_client(execute_frame("shared_portal")).ok());

  {
    auto portal_session = make_ready_session();
    portal_session->set_tenant("tenant-a");
    PG_CHECK(portal_session->feed_client(parse_frame("a_stmt", "SELECT 1")).ok());
    PG_CHECK(portal_session->feed_client(bind_frame("named_portal", "a_stmt", {}, {})).ok());

    portal_session->set_tenant("tenant-b");
    PG_CHECK(portal_session->feed_client(parse_frame("b_stmt", "SELECT 2")).ok());
    const FeedResult cross_portal_rebind =
        portal_session->feed_client(bind_frame("named_portal", "b_stmt", {}, {}));
    PG_CHECK_CODE(cross_portal_rebind, IssueCode::PortalTenantMismatch);
  }
}

void test_scram_plus_channel_binding() {
  Bytes certificate_hash(32U, 0);
  for (size_t i = 0; i < certificate_hash.size(); ++i) {
    certificate_hash[i] = static_cast<uint8_t>((i * 7U + 1U) & 0xFFU);
  }
  const std::string gs2_header = "p=tls-server-end-point,,";

  {
    GuardSession session;
    PG_CHECK(session.feed_client(ssl_request()).ok());
    PG_CHECK(session.feed_server(Bytes{static_cast<uint8_t>('S')}).ok());
    TlsChannelBinding binding;
    binding.tls_active = true;
    binding.server_end_point_sha256 = certificate_hash;
    session.set_tls_channel_binding(binding);
    PG_CHECK(session.feed_client(startup_message()).ok());
    const Bytes mechanisms = c_string("SCRAM-SHA-256-PLUS");
    PG_CHECK(session.feed_server(authentication_frame(10, mechanisms)).ok());

    const std::string initial = "p=tls-server-end-point,,n=alice,r=plus-nonce";
    PG_CHECK(session.feed_client(sasl_initial_frame("SCRAM-SHA-256-PLUS", initial)).ok());

    Bytes binding_data = bytes_from_string(gs2_header);
    binding_data.insert(binding_data.end(), certificate_hash.begin(), certificate_hash.end());
    const std::string final_message =
        "c=" + base64_encode(binding_data) + ",r=plus-nonce,p=proof";
    const FeedResult final_result =
        session.feed_client(password_frame(bytes_from_string(final_message)));
    PG_CHECK(final_result.ok());
    if (!final_result.ok()) {
      std::cerr << "PLUS binding failed: " << issue_code_name(final_result.issue.code)
                << ' ' << final_result.issue.message << '\n';
    }
  }

  {
    GuardSession session;
    PG_CHECK(session.feed_client(startup_message()).ok());
    PG_CHECK(session.feed_server(authentication_frame(10, c_string("SCRAM-SHA-256-PLUS"))).ok());
    const std::string initial = "p=tls-server-end-point,,n=alice,r=bad-nonce";
    const FeedResult result =
        session.feed_client(sasl_initial_frame("SCRAM-SHA-256-PLUS", initial));
    PG_CHECK_CODE(result, IssueCode::SaslChannelBindingMissing);
  }

  {
    GuardSession session;
    PG_CHECK(session.feed_client(ssl_request()).ok());
    PG_CHECK(session.feed_server(Bytes{static_cast<uint8_t>('S')}).ok());
    TlsChannelBinding binding;
    binding.tls_active = true;
    Bytes wrong_hash(32U, 9U);
    binding.server_end_point_sha256 = wrong_hash;
    session.set_tls_channel_binding(binding);
    PG_CHECK(session.feed_client(startup_message()).ok());
    PG_CHECK(session.feed_server(authentication_frame(10, c_string("SCRAM-SHA-256-PLUS"))).ok());
    PG_CHECK(session.feed_client(
        sasl_initial_frame("SCRAM-SHA-256-PLUS", "p=tls-server-end-point,,n=alice,r=bad")).ok());

    Bytes binding_data = bytes_from_string(gs2_header);
    binding_data.insert(binding_data.end(), certificate_hash.begin(), certificate_hash.end());
    const std::string final_message =
        "c=" + base64_encode(binding_data) + ",r=bad,p=proof";
    const FeedResult result =
        session.feed_client(password_frame(bytes_from_string(final_message)));
    PG_CHECK_CODE(result, IssueCode::SaslChannelBindingMismatch);
  }
}

}  // namespace

int main() {
  test_startup_frame_parsing();
  test_ssl_buffer_injection();
  test_authentication_downgrade();
  test_sql_lexing_and_smuggling();
  test_forbidden_sql_commands();
  test_unauthenticated_extended_messages();
  test_extended_query_state_machine();
  test_copy_data_gate();
  test_tenant_isolation();
  test_scram_plus_channel_binding();

  std::cout << "pg_guard tests: " << (g_checks - g_failures) << '/' << g_checks
            << " checks passed\n";
  if (g_failures != 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "all pg_guard tests passed\n";
  return 0;
}
