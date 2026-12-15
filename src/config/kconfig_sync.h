#ifndef TELLICO_KCONFIG_SYNC_H
#define TELLICO_KCONFIG_SYNC_H

#include <KConfigBase>

namespace Tellico {

inline bool syncConfig(KConfigBase& config_) {
#if KCONFIG_VERSION_MAJOR > 6 || (KCONFIG_VERSION_MAJOR == 6 && KCONFIG_VERSION_MINOR >= 33)
  return config_.syncNow();
#else
  return config_.sync();
#endif
}

}

#endif
