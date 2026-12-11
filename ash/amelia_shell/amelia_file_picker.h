#ifndef ASH_AMELIA_SHELL_AMELIA_FILE_PICKER_H_
#define ASH_AMELIA_SHELL_AMELIA_FILE_PICKER_H_

#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"

namespace ash::amelia {

enum class AmeliaFilePickerMode {
  kOpenFile,
  kOpenFileOrDirectory,
};

struct AmeliaFilePickerOptions {
  AmeliaFilePickerOptions();
  AmeliaFilePickerOptions(const AmeliaFilePickerOptions&);
  AmeliaFilePickerOptions& operator=(const AmeliaFilePickerOptions&);
  ~AmeliaFilePickerOptions();

  std::u16string title = u"Choose File";
  AmeliaFilePickerMode mode = AmeliaFilePickerMode::kOpenFile;
  base::FilePath initial_dir;
  std::vector<std::string> allowed_extensions;
};

void ShowAmeliaFilePicker(
    const AmeliaFilePickerOptions& options,
    base::OnceCallback<void(const base::FilePath&)> callback);

}

#endif
