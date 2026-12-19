#include "nvs_budget.h"
#include <assert.h>
int main(void) {
    assert(!lab_write_fits(0, 309));
    assert(!lab_write_fits(533, 309));
    assert(lab_write_fits(534, 309));
    assert(lab_write_fits(546, 512));
    assert(!lab_write_fits(4096, 513));
    assert(!lab_write_fits(4096, 0));
}
