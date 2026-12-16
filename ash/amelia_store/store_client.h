#ifndef ASH_AMELIA_STORE_STORE_CLIENT_H_
#define ASH_AMELIA_STORE_STORE_CLIENT_H_

#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/ref_counted.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/task_runner.h"
#include "ui/gfx/image/image_skia.h"

namespace ash::amelia_store {

std::string GetDistroPackageRepoLabel();

struct StoreProviderInfo {
  std::string id;
  std::string display_name;
};

struct StoreAppSourceOption {
  std::string source;
  std::string app_id;
  std::string package_name;
  std::string remote;
  std::string version;
  std::string desktop_id;
  bool installed = false;
  bool update_available = false;
};

struct StoreAppEntry {
  StoreAppEntry();
  StoreAppEntry(const StoreAppEntry&);
  StoreAppEntry(StoreAppEntry&&);
  StoreAppEntry& operator=(const StoreAppEntry&);
  StoreAppEntry& operator=(StoreAppEntry&&);
  ~StoreAppEntry();

  std::string app_id;
  std::string name;
  std::string summary;
  std::string description;
  std::string developer;
  std::string license;
  std::string homepage_url;
  std::string source;
  std::string package_name;
  std::vector<std::string> categories;
  std::vector<std::string> keywords;
  std::string icon_name;
  std::string icon_url;
  std::vector<std::string> screenshots;
  std::string version;
  std::string desktop_id;
  bool installed = false;
  bool update_available = false;
  bool featured = false;
  std::vector<StoreAppSourceOption> sources;

  bool IsGame() const;
};

struct StoreCatalogResult {
  StoreCatalogResult();
  StoreCatalogResult(const StoreCatalogResult&);
  StoreCatalogResult(StoreCatalogResult&&);
  StoreCatalogResult& operator=(const StoreCatalogResult&);
  StoreCatalogResult& operator=(StoreCatalogResult&&);
  ~StoreCatalogResult();

  bool ok = false;
  std::string error;
  std::vector<StoreProviderInfo> providers;
  std::vector<StoreAppEntry> apps;
};

class StoreRpcClient {
 public:
  StoreRpcClient();
  StoreRpcClient(const StoreRpcClient&) = delete;
  StoreRpcClient& operator=(const StoreRpcClient&) = delete;
  ~StoreRpcClient();

  using CatalogCallback = base::OnceCallback<void(StoreCatalogResult)>;
  using ImageCallback = base::OnceCallback<void(gfx::ImageSkia)>;
  using OpCallback = base::OnceCallback<void(bool ok, std::string message)>;

  void LoadCatalog(bool force_refresh, CatalogCallback callback);
  void FetchImage(const std::string& url, ImageCallback callback);
  void InstallApp(const std::string& app_id, OpCallback callback);
  void UninstallApp(const std::string& app_id, OpCallback callback);
  void UpdateApp(const std::string& app_id, OpCallback callback);
  void UpdateAll(OpCallback callback);
  void RefreshMetadata(OpCallback callback);
  void LaunchApp(const std::string& app_id, const std::string& desktop_id = "");

 private:
  scoped_refptr<base::TaskRunner> read_worker_;
  scoped_refptr<base::SequencedTaskRunner> op_worker_;
};

}

#endif
