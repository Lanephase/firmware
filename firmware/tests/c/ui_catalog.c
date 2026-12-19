#include "model.h"
#include <assert.h>
int main(void) {
    assert(lp_language_decode((const uint8_t *)"af") == 17);
    assert(lp_language_index(17) == 2);
    assert(lp_language_at(2) == 17);
    assert(lp_language_index(3) == -1);
    assert(lp_language_at(3) == LP_LANG_UNSET);
}
