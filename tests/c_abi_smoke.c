/* Pure-C consumer of the stable amf3 C ABI (links the shared library). */
#include "amf3/c_api.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

static void check(int condition, const char* what) {
  if (!condition) {
    printf("[FAIL] %s\n", what);
    ++failures;
  } else {
    printf("[PASS] %s\n", what);
  }
}

int main(void) {
  check(strcmp(amf3_version(), "1.0.0") == 0, "version");

  /* "hi" as an AMF3 string: 0x06 marker + inline len-2 header 0x05 + bytes. */
  const unsigned char hi[] = {0x06, 0x05, 'h', 'i'};
  char* json = NULL;
  char* error = NULL;
  int rc = amf3_decode_json(hi, sizeof(hi), 0, &json, &error);
  check(rc == 0, "clean decode returns 0");
  check(json != NULL && strstr(json, "\"type\":\"string\"") != NULL,
        "json contains string type");
  check(json != NULL && strstr(json, "hi") != NULL, "json contains text");
  check(error == NULL, "no error string on clean stream");
  amf3_free_string(json);
  amf3_free_string(error);

  /* Illegal marker: strict call returns 1 with an error description. */
  const unsigned char bad[] = {0xFF};
  char* bad_json = NULL;
  char* bad_error = NULL;
  rc = amf3_decode_json(bad, sizeof(bad), 0, &bad_json, &bad_error);
  check(rc == 1, "illegal marker returns 1");
  check(bad_error != NULL && strstr(bad_error, "IllegalMarker") != NULL,
        "error names IllegalMarker");
  check(bad_json != NULL, "json document still produced");
  amf3_free_string(bad_json);
  amf3_free_string(bad_error);

  /* Recovery flag on 01 FE 04 2A: two messages recovered around the bad byte. */
  const unsigned char recovered[] = {0x01, 0xFE, 0x04, 0x2A};
  char* rec_json = NULL;
  char* rec_error = NULL;
  rc = amf3_decode_json(recovered, sizeof(recovered), AMF3_FLAG_RECOVER,
                        &rec_json, &rec_error);
  check(rc == 1, "recover with diagnostics returns 1");
  check(rec_json != NULL && strstr(rec_json, "\"messages\":[") != NULL,
        "recovered json has messages array");
  check(rec_json != NULL && strstr(rec_json, "\"resume_offset\":2") != NULL,
        "recovery resume offset is 2");
  check(rec_json != NULL && strstr(rec_json, "\"i29\":42") != NULL,
        "recovered integer 42 present");
  amf3_free_string(rec_json);
  amf3_free_string(rec_error);

  /* Empty stream is reported as EmptyStream. */
  char* empty_json = NULL;
  char* empty_error = NULL;
  rc = amf3_decode_json(NULL, 0, 0, &empty_json, &empty_error);
  check(rc == 1 && empty_error != NULL &&
            strstr(empty_error, "EmptyStream") != NULL,
        "empty stream reports EmptyStream");
  amf3_free_string(empty_json);
  amf3_free_string(empty_error);

  printf("c_abi_smoke: %s\n", failures == 0 ? "OK" : "FAILED");
  return failures == 0 ? 0 : 1;
}
