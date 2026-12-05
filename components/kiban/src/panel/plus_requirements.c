// Build-time checks for the Plus panel driver (design/005 §1.2). plus_bus.c restarts the GDMA channel from a
// GPTimer ISR, so the GDMA control functions and both ISR handlers must be in IRAM (a flash access from the ISR
// while the cache is off would crash).
#include "sdkconfig.h"

#if !CONFIG_GDMA_CTRL_FUNC_IN_IRAM
#error "kiban (E-Ink 4 Plus panel) needs CONFIG_GDMA_CTRL_FUNC_IN_IRAM=y in the product's sdkconfig.defaults"
#endif
#if !CONFIG_GDMA_ISR_HANDLER_IN_IRAM
#error "kiban (E-Ink 4 Plus panel) needs CONFIG_GDMA_ISR_HANDLER_IN_IRAM=y in the product's sdkconfig.defaults"
#endif
#if !CONFIG_GPTIMER_ISR_HANDLER_IN_IRAM
#error "kiban (E-Ink 4 Plus panel) needs CONFIG_GPTIMER_ISR_HANDLER_IN_IRAM=y in the product's sdkconfig.defaults"
#endif

typedef int kiban_plus_requirements_checked;   // a translation unit must not be empty (ISO C)
