#ifndef ASH_AMELIA_STORE_STORE_APPSTREAM_PROVIDER_H_
#define ASH_AMELIA_STORE_STORE_APPSTREAM_PROVIDER_H_

#include <string>

#include "ash/amelia_store/store_client.h"

namespace ash::amelia_store {

std::string ResolveLocalPngIconUrl(const std::string& icon_name);
void InvalidateLocalAppStreamCatalogCache();
StoreCatalogResult LoadLocalAppStreamCatalog(bool force_refresh);

}

#endif
