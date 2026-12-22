# JBRInstaller

C++20 安装器，提供原生 Win32 中文界面与命令行入口，从 [JetBrainsRuntime Releases](https://github.com/JetBrains/JetBrainsRuntime/releases) 分页读取发布说明，按 Windows 原生架构列出 JBRSDK。支持 x64 和 ARM64 识别，已在 Windows 11 x64 验证。

## 图形界面

运行 `build\Release\JBRInstallerUI.exe`。默认加载全部发布，选择 jbr11、jbr17、jbr21 或手动输入分支名后点击“刷新列表”。选中构建，指定安装父目录并按需勾选系统设置，点击“安装”核对更改。下载与解压在后台执行，窗口显示已下载的 MiB 数。确认前可取消，操作开始后需等到完成再关闭。

图形版在启动时通过 Windows UAC 请求管理员权限，取消授权后不会打开窗口。若只需查询版本或以普通权限安装到个人目录，可使用命令行版并保持系统设置不变。

## 构建与启动

使用安装了桌面 C++ 工作负载和 Windows SDK（含 C++/WinRT）的 Visual Studio 2022 或更新版本，以及支持该生成器的 CMake。解压使用 Windows 自带的 tar.exe。

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\build\Release\JBRInstaller.exe --list
.\build\Release\JBRInstaller.exe
```

默认在管理员终端运行，安装到 Program Files 下的 `JetBrains\JBRSDK\<构建名>`。普通用户可以指定可写父目录并跳过系统设置。

```powershell
.\build\Release\JBRInstaller.exe --dir "$HOME\JDKs"
.\build\Release\JBRInstaller.exe --list --page 2
```

使用 `--branch tree/jbr11 --list` 查看 JBR 11，使用 `--branch jbr11` 进入安装。jbr21 从全部发布中按 Java 21 筛选，当前页无匹配时请翻页。其他分支读取该分支 README 直接链接的发布，jbr11 和 jbr17 会额外筛选主版本，可能不包含所有历史构建。省略该参数可浏览整个仓库的发布列表。

每页读取 10 条发布记录。输入序号选择构建，输入 n 翻页，q 退出。普通开发可选标准版，需要内嵌浏览器时选带 jcef 的构建，调试虚拟机时可选 fastdebug。具体选项以该页文件名为准。仅接受发布说明中带校验链接的 JetBrains SDK，跳过符号包，同一构建优先 ZIP。旧版链接格式可能无法识别。

确认安装时输入小写 y。程序从 JetBrains 下载，在临时目录校验 SHA-512 或 SHA-256 并解压，检查 java.exe 和 javac.exe 后移入目标目录。已有同名目录时停止。网络请求每次等待上限为三分钟，GitHub 匿名访问受限时请稍后重试。

## 系统设置

所有更改均需管理员权限，直接回车默认保留原设置。将 SDK 用于系统配置时，请使用仅管理员可写的安装位置。

- JAVA_HOME 选 y 会创建或覆盖系统变量，指向本次安装目录。
- Path 选 y 会把 `%JAVA_HOME%\bin` 放在系统 Path 首位并去重。单独选此项会使用已有的系统 JAVA_HOME，缺失时配置报错。修改后重新打开终端，用 `where.exe java` 和 `java -version` 检查解析结果。
- JavaSoft 输入 keep、replace 或 clear，分别保留、改为指向新 SDK、清空活动注册项。

**注册表范围**仅为 64 位 `HKLM\SOFTWARE\JavaSoft` 下的 JDK、JRE、Java Development Kit 和 Java Runtime Environment 四棵子树。它们可能由 Oracle 和其他发行商共享。replace 和 clear 都会把已有子树改名为带 `.JBRInstaller-数字` 后缀的备份。replace 再以 Java 主版本写入 CurrentVersion、JavaHome 和 RuntimeLib。不会卸载 Oracle Java，也不会清理 32 位视图、更新器或卸载信息。

如需恢复，使用管理员权限打开 regedit，先将新建的同名项改名保留，再将对应备份恢复为原名。环境变量需单独恢复，建议修改前记录原值。系统设置在 SDK 安装后依次写入，失败时已完成的操作不会自动回滚。

## 代码结构

`src/installer.hpp` 定义平台接口，`src/catalog.cpp` 负责可移植的版本筛选与校验文本解析。Windows 下载、安装与系统配置位于 `src/windows.cpp` 和 `src/settings.cpp`。其他平台仅构建核心库和离线测试。Windows 测试使用临时 HKCU 子树，结束后删除。
