#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "yyjson.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL: %s (line %d)\n", #c, __LINE__); fails++; } } while (0)

int main(void) {
  const char *in = "{\"id\":9223372036854775807,\"u\":18446744073709551615,\"f\":1.5,\"s\":\"\xc3\xa9\"}";
  yyjson_doc *doc = yyjson_read(in, strlen(in), 0);
  CHECK(doc != NULL);
  if (!doc) return 1;
  yyjson_val *root = yyjson_doc_get_root(doc);
  /* yyjson types every non-negative integer as uint, so INT64_MAX is is_int and is_uint, not is_sint;
     only a negative integer is is_sint. Callers range-check with yyjson_is_int and yyjson_get_sint. */
  yyjson_val *id = yyjson_obj_get(root, "id");
  CHECK(yyjson_is_int(id));
  CHECK(yyjson_is_uint(id));
  CHECK(yyjson_get_sint(id) == INT64_MAX);
  yyjson_doc *neg = yyjson_read("-9223372036854775808", 20, 0);
  CHECK(neg && yyjson_is_sint(yyjson_doc_get_root(neg)));
  yyjson_doc_free(neg);
  CHECK(yyjson_is_uint(yyjson_obj_get(root, "u")));
  CHECK(yyjson_is_real(yyjson_obj_get(root, "f")));
  size_t len = 0;
  char *out = yyjson_write(doc, 0, &len);
  CHECK(out != NULL);
  CHECK(out && len == strlen(in) && memcmp(out, in, len) == 0);
  free(out);
  yyjson_doc_free(doc);
  if (fails) return 1;
  printf("PASS: yyjson reads and writes int64, uint64, double and UTF-8 back byte for byte\n");
  return 0;
}
