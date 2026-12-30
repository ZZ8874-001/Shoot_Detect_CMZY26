# 固件发布目录约定

每个版本使用独立目录。HEX直接放版本目录，多变体时放相应变体目录；BIN和ELF一起放该目录下的`artifacts/`。构建使用版本下被Git忽略的`.build/`，MAP、O、D、LST等不作为发布文件。

```text
release/<version>/
  README.md
  SHA256SUMS
  SOURCE_SHA256SUMS          可选：当时关键源码校验
  Shoot_Detect_CMZY26.hex
  artifacts/
    Shoot_Detect_CMZY26.bin
    Shoot_Detect_CMZY26.elf
  .build/                   Git忽略，保留MAP和中间文件供本地排查
```

多变体采用`<version>/normal/`、`<version>/bypass/`，各自包含HEX和`artifacts/`；独立构建目录为`<version>/.build/normal/`、`<version>/.build/bypass/`。版本根说明与汇总校验保留。

新版本示例（请使用尚未发布的目录名）：

```powershell
New-Item -ItemType Directory -Path 'release/<new-version>/.build/bypass' -Force | Out-Null
py -3 tools/check_adc_configuration.py
make -s -j8 BUILD_DIR=release/<new-version>/.build/bypass ANALOG_CHECK_BYPASS=1
py -3 tools/check_driver_build.py release/<new-version>/.build/bypass/Shoot_Detect_CMZY26.elf
py -3 tools/package_release.py release/<new-version>/.build/bypass release/<new-version>/bypass
```

发布脚本只复制HEX、BIN、ELF并生成校验，不删除输入构建目录。若目标已经存在不同内容的镜像，会拒绝覆盖，要求使用新版本目录。发布前仍执行必要的宿主测试和内存检查；打包不替代验证。Ozone加载`artifacts/`内与烧录HEX同版的ELF。

`.gitignore`只允许release下HEX/BIN/ELF、Markdown说明及两种SHA256清单；`.build/`全部忽略。旧版本本次仅整理路径，镜像字节及其原始SHA256保持。旧构建命令作为当时记录，后续构建统一使用上述目录；不得覆盖已发布版本。原Git已跟踪的中间文件旧路径会显示删除，新位置均忽略，提交本次整理后不再跟踪。
