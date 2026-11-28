// Unit tests for the pure helpers. Build and run with `make test`.
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>

#include "auth.h"
#include "drive.h"
#include "mailbox.h"
#include "utils.h"
#include "KVShashring.h"
#include "KVStablet.h"

static int failures = 0;
static int checks = 0;

#define CHECK(cond) do { \
    ++checks; \
    if (!(cond)) { ++failures; std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: " #cond << std::endl; } \
} while (0)

#define CHECK_EQ(a, b) do { \
    ++checks; \
    auto va = (a); auto vb = (b); \
    if (!(va == vb)) { ++failures; std::cerr << __FILE__ << ":" << __LINE__ << ": " #a " == " #b \
        << "\n    got:      [" << va << "]\n    expected: [" << vb << "]" << std::endl; } \
} while (0)

static void testUrlCoding() {
    const std::string raw = "files:alice:file:/my notes/a+b&c=d%.txt";
    CHECK_EQ(urlDecode(urlEncode(raw)), raw);
    CHECK_EQ(urlEncode("a b"), std::string("a%20b"));
    CHECK_EQ(urlDecode(urlEncode("中文.txt")), std::string("中文.txt"));
    auto params = parseQueryString("row=" + urlEncode(raw) + "&col=data");
    CHECK_EQ(params["row"], raw);
    CHECK_EQ(params["col"], std::string("data"));
}

static void testJson() {
    CHECK_EQ(escape_json("say \"hi\"\\\n"), std::string("say \\\"hi\\\"\\\\\\n"));
    CHECK_EQ(escape_json("héllo 中"), std::string("héllo 中"));   // UTF-8 kept as-is
    CHECK_EQ(escape_json(std::string("\x01", 1)), std::string("\\u0001"));

    const std::string body =
        R"({"to":"bob","nested":{"to":"wrong","list":[1,"x",{"a":null}]},)"
        R"("subject":"He said \"hi\"","message":"line1\nline2 \u00e9 \ud83d\ude00 C:\\dir","n":42})";
    CHECK_EQ(json_get_string(body, "to"), std::string("bob"));
    CHECK_EQ(json_get_string(body, "subject"), std::string("He said \"hi\""));
    CHECK_EQ(json_get_string(body, "message"), std::string("line1\nline2 é 😀 C:\\dir"));
    CHECK_EQ(json_get_string(body, "missing"), std::string(""));
    CHECK_EQ(json_get_string("not json", "to"), std::string(""));
    // Round trip through escape_json
    const std::string tricky = "quote \" backslash \\ tab\t newline\n 中文";
    CHECK_EQ(json_get_string("{\"k\":\"" + escape_json(tricky) + "\"}", "k"), tricky);
}

static void testTemplates() {
    std::unordered_map<std::string, std::string> vars = {
        {"storage_used", "WRONG"},
        {"storage_used_formatted", "12 KB"},
        {"name", "$storage_used {{name}}"},
    };
    // Longest placeholder wins, and substituted values are not re-scanned.
    CHECK_EQ(renderTemplate("$storage_used_formatted|$storage_used|$name|{{name}}|${js}|$unknown", vars),
             std::string("12 KB|WRONG|$storage_used {{name}}|$storage_used {{name}}|${js}|$unknown"));
    CHECK_EQ(htmlEscape("<img src=x onerror=\"a('b')\">&"),
             std::string("&lt;img src=x onerror=&quot;a(&#39;b&#39;)&quot;&gt;&amp;"));
}

static void testDrivePaths() {
    CHECK(drive::isValidName("report final (v2).pdf"));
    CHECK(drive::isValidName("中文 文件.txt"));
    CHECK(!drive::isValidName(""));
    CHECK(!drive::isValidName(".."));
    CHECK(!drive::isValidName("a,b"));
    CHECK(!drive::isValidName("a/b"));
    CHECK(!drive::isValidName("a:b"));
    CHECK(!drive::isValidName(std::string("a\nb")));
    CHECK(!drive::isValidName(std::string(256, 'x')));

    CHECK_EQ(drive::normalizePath(""), std::string("/"));
    CHECK_EQ(drive::normalizePath("/"), std::string("/"));
    CHECK_EQ(drive::normalizePath("a//b/"), std::string("/a/b"));
    CHECK_EQ(drive::normalizePath("/a/../etc"), std::string(""));
    CHECK_EQ(drive::joinPath("/", "x"), std::string("/x"));
    CHECK_EQ(drive::joinPath("/a", "x"), std::string("/a/x"));
}

static void testAuth() {
    CHECK(auth::isValidUsername("alice"));
    CHECK(auth::isValidUsername("a.b_c-9"));
    CHECK(!auth::isValidUsername(""));
    CHECK(!auth::isValidUsername(".alice"));
    CHECK(!auth::isValidUsername("alice:folder"));
    CHECK(!auth::isValidUsername("al ice"));
    CHECK(!auth::isValidUsername("alice@penncloud"));
    CHECK(!auth::isValidUsername(std::string(33, 'a')));

    std::string h1 = auth::hashPassword("s3cret");
    std::string h2 = auth::hashPassword("s3cret");
    CHECK(h1 != h2);   // salted
    CHECK(h1.rfind("pbkdf2$", 0) == 0);
    bool upgrade = true;
    CHECK(auth::verifyPassword("s3cret", h1, &upgrade));
    CHECK(!upgrade);
    CHECK(!auth::verifyPassword("S3cret", h1));
    CHECK(!auth::verifyPassword("", h1));
    CHECK(!auth::verifyPassword("s3cret", "pbkdf2$1$zz$zz"));
    // Accounts from before hashing still log in, and are flagged for upgrade
    CHECK(auth::verifyPassword("demo123", "demo123", &upgrade));
    CHECK(upgrade);
    CHECK(!auth::verifyPassword("demo12", "demo123"));

    std::string token = auth::randomToken(32);
    CHECK_EQ(token.size(), size_t(32));
    CHECK(std::all_of(token.begin(), token.end(), [](unsigned char c) { return std::isalnum(c); }));
    CHECK(token != auth::randomToken(32));
}

static void testMail() {
    std::vector<std::string> rcpts;
    std::string bad;
    CHECK(mailbox::parseRecipients("bob, Carol <carol@example.com>; bob@penncloud", rcpts, bad));
    CHECK_EQ(rcpts.size(), size_t(2));
    CHECK_EQ(rcpts[0], std::string("bob@penncloud"));
    CHECK_EQ(rcpts[1], std::string("carol@example.com"));
    CHECK(!mailbox::parseRecipients("bob, not an address", rcpts, bad));
    CHECK_EQ(bad, std::string("not an address"));
    CHECK(!mailbox::parseRecipients(" , ", rcpts, bad));

    CHECK_EQ(mailbox::toCrlf("a\nb\r\nc"), std::string("a\r\nb\r\nc"));
    CHECK_EQ(mailbox::dotStuff(".start\r\nmid.dle\r\n.\r\n"), std::string("..start\r\nmid.dle\r\n..\r\n"));
    CHECK(mailbox::isLocalAddress("bob@penncloud"));
    CHECK(mailbox::isLocalAddress("bob@PennCloud"));
    CHECK(!mailbox::isLocalAddress("bob@penncloud.com"));
    CHECK_EQ(mailbox::localUser("bob@penncloud"), std::string("bob"));

    std::string msg = mailbox::buildMessage("alice@penncloud", {"bob@penncloud"}, "Héllo", "line1\n.\nline3");
    CHECK(msg.find("Subject: =?UTF-8?B?") != std::string::npos);
    CHECK(msg.find("\r\n\r\nline1\r\n.\r\nline3") != std::string::npos);

    ParsedEmail parsed = parse_stored_email("From <alice@penncloud> Sat Nov 07 01:02:03 2026\n" + msg);
    CHECK_EQ(parsed.sender, std::string("alice@penncloud"));
    CHECK_EQ(parsed.time, std::string("Sat Nov 07 01:02:03 2026"));
    CHECK_EQ(parsed.subject, std::string("Héllo"));
    CHECK_EQ(parsed.to, std::string("bob@penncloud"));
    CHECK_EQ(parsed.body, std::string("line1\n.\nline3"));

    // Format written by the original frontend: no blank line after Subject
    ParsedEmail legacy = parse_stored_email("From <bob@penncloud> Mon May 05 10:00:00 2025\nSubject: hi\r\nhello there\r\n\n");
    CHECK_EQ(legacy.subject, std::string("hi"));
    CHECK_EQ(legacy.body, std::string("hello there"));

    CHECK_EQ(decode_mime_header("=?utf-8?q?caf=C3=A9_au?= =?UTF-8?B?bGFpdA==?= ok"), std::string("café aulait ok"));
}

static void testTablet() {
    KVS::Tablet tablet;
    std::string row = "files:alice:file:/my notes.txt", col = "size", v1 = "1", v2 = "2";
    tablet.putCell(row, col, v1);
    CHECK(!tablet.cPut(row, col, "9", "3"));
    CHECK(tablet.cPut(row, col, v1, v2));
    auto cell = tablet.getCell(row, col);
    CHECK(cell != nullptr);
    CHECK_EQ(std::string(cell->value.begin(), cell->value.end()), v2);   // cPut really writes

    std::string binRow = "blobs:x:chunk:0", data = "data", bin = std::string("\0\xff\n bytes", 9);
    tablet.putCell(binRow, data, bin);

    std::stringstream snap(std::ios::in | std::ios::out | std::ios::binary);
    tablet.doCheckPoint(snap);
    KVS::Tablet restored;
    restored.loadFromCheckPoint(snap);
    auto c1 = restored.getCell(row, col);
    auto c2 = restored.getCell(binRow, data);
    CHECK(c1 && std::string(c1->value.begin(), c1->value.end()) == v2);
    CHECK(c2 && std::string(c2->value.begin(), c2->value.end()) == bin);

    CHECK(restored.delCell(row, col));
    CHECK(!restored.hasRow(row));
    restored.replaceRow(row, tablet.getCellRow(row));
    CHECK(restored.hasRow(row));
}

static void testHashRing() {
    KVS::HashRing ring(30);
    ring.reset({"127.0.0.1:8001", "127.0.0.1:8002", "127.0.0.1:8003", "127.0.0.1:8004"}, 30);
    auto r = ring.getReplicas("users:alice", 3);
    CHECK_EQ(r.size(), size_t(3));
    CHECK(r[0] != r[1] && r[1] != r[2] && r[0] != r[2]);
    CHECK(r == ring.getReplicas("users:alice", 3));   // deterministic
    CHECK_EQ(ring.getReplicas("users:alice", 10).size(), size_t(4));
    ring.reset({}, 30);
    CHECK(ring.getReplicas("users:alice", 3).empty());
}

int main() {
    testUrlCoding();
    testJson();
    testTemplates();
    testDrivePaths();
    testAuth();
    testMail();
    testTablet();
    testHashRing();
    std::cout << (checks - failures) << "/" << checks << " checks passed" << std::endl;
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
