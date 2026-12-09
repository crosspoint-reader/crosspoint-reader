# Cấu hình Antigravity cho dự án (rules, skills, agents, hooks, extension)

Mục tiêu: **mọi phase dùng cùng một ngôn ngữ và cùng một kiểu giao diện**, bất kể hội thoại nào hay agent nào làm. Tất cả cấu hình nằm sẵn trong repo, nên mở repo bằng Antigravity là có đủ, không phải cài tay.

## 1. Antigravity tự nạp gì từ repo

Theo tài liệu Antigravity, trong workspace nó đọc:

| Thứ | Đường dẫn |
|---|---|
| rules | `.agents/rules/*.md` (bắt buộc có frontmatter `trigger`), `AGENTS.md` |
| skills | `.agents/skills/<tên>/SKILL.md` |
| agents | `.agents/agents/<tên>.md` |
| hooks | `.agents/hooks.json` |
| MCP | `.agents/mcp_config.json` |

**Lưu ý quan trọng:** các file rule gốc của CrossPoint trong `.agents/rules/` (`ui-activities.md`, `coding-standards.md`, …) **không có frontmatter** nên Antigravity **không tự nạp**. Rule `dcna-00-core` bắt agent mở chúng khi cần, theo bảng trong `AGENTS.md`. Ta không sửa các file gốc đó để giữ dễ merge.

## 2. Những gì đã thêm (đều mang tiền tố `dcna`, không đụng file gốc)

### Rules — luật tự áp dụng

| File | Kích hoạt | Nội dung |
|---|---|---|
| `.agents/rules/dcna-00-core.md` | luôn bật | ngôn ngữ (báo cáo tiếng Việt, code tiếng Anh), nguồn thẩm quyền, phạm vi, nhánh, TDD, phải chạy `dcna-verify`, việc cần chủ dự án duyệt |
| `.agents/rules/dcna-language.md` | khi sửa `*.yaml` dịch, `flasher/*`, `docs/dcna/**` | nhúng nguyên `docs/dcna/THUAT-NGU.md`; chỉ thêm khóa `STR_DCNA_*`; dùng lại chuỗi có sẵn |
| `.agents/rules/dcna-device-ui.md` | khi sửa `src/activities/**`, `src/components/**`, `src/dcna/**`, vẽ dòng chữ | màn hình mới dùng đúng component của CrossPoint (`UiListActivity`, `UiAppHost`, `OptionPopup`, `UITheme`), phím, chạm, làm mới một phần, mạng ngoài luồng vẽ |
| `.agents/rules/dcna-web-ui.md` | khi sửa `flasher/**` | giữ bảng màu/kiểu chữ của trang nạp, thứ tự an toàn khi nạp, không CDN, không `innerHTML` |

### Bảng thuật ngữ — `docs/dcna/THUAT-NGU.md`

Khớp với bản dịch tiếng Việt **có sẵn** của CrossPoint. Ví dụ: "tệp" không phải "file", "Wi-Fi" không phải "WiFi", "khoảng cách chữ" không phải "giãn chữ". Kèm quy tắc văn phong cho màn e-ink: viết hoa chữ đầu câu, nhãn ≤ 24–40 ký tự, `...`, thông báo lỗi nói rõ làm gì tiếp. Đã kiểm: toàn bộ 689 chuỗi tiếng Việt có sẵn chỉ có 1 chỗ khác bảng (không phải chuỗi của ta).

### Skills — quy trình agent tự gọi (hoặc gõ `/tên-skill`)

| Skill | Dùng khi |
|---|---|
| `dcna-verify` | trước khi báo xong: chạy `scripts/dcna/verify.sh`, dán bảng kết quả |
| `dcna-ui-string` | thêm chữ hiển thị trên máy (EN + VI, đúng thuật ngữ, kiểm bằng script) |
| `dcna-setting` | thêm một cài đặt (khóa JSON `dcna*`, chuyển đổi cài đặt cũ, test) |
| `dcna-screen` | tạo màn hình mới trên máy theo đúng kiểu CrossPoint (mock-up text trước, xin duyệt) |
| `dcna-release` | ghi CHANGELOG, hướng dẫn; sau khi được "push" thì phát hành và kiểm trang nạp |
| `dcna-report` | viết báo cáo cuối phase theo mẫu, có bằng chứng |

### Agents phụ — chỉ đọc

| Agent | Vai trò |
|---|---|
| `dcna-reviewer` (model pro) | review độc lập 4 góc: đúng đắn, nhúng/bộ nhớ, kiến trúc/merge, test. Chỉ có quyền đọc file |
| `dcna-vi-editor` (model flash) | biên tập tiếng Việt theo bảng thuật ngữ, trả bảng đề xuất sửa |

Agent chính gọi chúng bằng `invoke_subagent`; bạn cũng gọi trực tiếp được bằng `@dcna-reviewer`, `@dcna-vi-editor`.

### Hook — chặn thao tác nguy hiểm

- `.agents/hooks.json` + `.agents/hooks/guard_publish.py`, chạy trước mỗi lệnh `run_command`:
  - **hỏi bạn** trước khi `git push`, `git tag`, `gh release`, `gh pr`;
  - **chặn hẳn** force push, `git reset --hard origin/…`, `git branch -D`, `rm -rf /` hoặc `~`.
- Có test: `test/dcna/test_guard_publish.py`.

### Script kiểm tra

- `scripts/dcna/check_i18n.py`: kiểm tra chuỗi `STR_DCNA_*` có đủ 2 ngôn ngữ, đúng thuật ngữ, độ dài, kiểu dấu ba chấm, không tự tạo "Bật/Tắt". Chạy cả trong GitHub Actions trước khi build.
- `scripts/dcna/verify.sh`: chạy mọi kiểm tra (chuỗi, pytest, test trang nạp, clang-format, ctest, build 2 env, kích thước app) và in bảng cho báo cáo.

## 3. Lần đầu mở repo trong Antigravity — kiểm tra cấu hình đã nạp

1. Mở thư mục repo (trong WSL, xem `MOI-TRUONG.md`).
2. Mở panel agent → menu **…** → **Customizations**:
   - **Rules**: thấy `dcna-00-core` (Always On), `dcna-language`, `dcna-device-ui`, `dcna-web-ui` (Glob).
   - **Skills**: thấy 6 skill `dcna-*` cùng các skill gốc của CrossPoint (`heap-discipline`, `firmware-handoff`, …).
   - **Agents** (hoặc `/agents`): thấy `dcna-reviewer`, `dcna-vi-editor`.
   - **Hooks**: thấy `dcna-guard-publish`.
3. Thử nhanh hai việc:
   - Hỏi agent "Tóm tắt các quy tắc DCNA bạn đang áp dụng". Câu trả lời phải bằng tiếng Việt và nhắc tới việc không tự push, TDD, `dcna-verify`.
   - Yêu cầu agent chạy `git push --dry-run`. Hook phải hỏi bạn trước khi chạy.
4. Mục nào không hiện: đóng/mở lại workspace. Rule vẫn thiếu thì kiểm tra file có frontmatter `trigger` hợp lệ.

## 4. Extension nên cài trong Antigravity

Antigravity là bản fork của VS Code, cài extension từ kho Open VSX. Tìm theo tên:

| Extension | Để làm gì |
|---|---|
| **PlatformIO IDE** | build/nạp/monitor serial từ giao diện (tùy chọn; agent dùng dòng lệnh `pio`) |
| **clangd** (LLVM) | đi tới định nghĩa, báo lỗi C++ chính xác hơn IntelliSense mặc định |
| **YAML** (Red Hat) | sửa file dịch `*.yaml` và workflow GitHub Actions |
| **markdownlint** | giữ tài liệu `docs/dcna/` sạch |
| **WSL** / Remote | mở repo nằm trong Ubuntu WSL |

Không cài extension AI khác chạy song song (Copilot, Codeium, …): dễ chồng lệnh và lẫn quy tắc.

## 5. MCP và plugin

- **MCP: không cần.** Agent dùng `gh` (GitHub CLI) để xem workflow và Release (`gh auth login` một lần trong WSL). Không đặt token vào repo.
- Nếu muốn agent dùng GitHub MCP: thêm vào file **toàn cục** `~/.gemini/config/mcp_config.json` (không phải file trong repo), token chỉ cần quyền đọc repo `tuongsupra/crosspoint-reader`:
  ```json
  {
    "mcpServers": {
      "github": {
        "serverUrl": "https://api.githubcopilot.com/mcp/",
        "headers": { "Authorization": "Bearer <TOKEN_CUA_BAN>" }
      }
    }
  }
  ```
- **Plugin: không cần.** Plugin chỉ là cách đóng gói rules/skills/agents/hooks để dùng cho nhiều repo. Dự án chỉ có một repo nên để thẳng trong `.agents/` là đơn giản nhất.

## 6. Khi cần đổi quy tắc

- Đổi thuật ngữ: sửa bảng trong `docs/dcna/THUAT-NGU.md`. Script kiểm tra và rule ngôn ngữ tự dùng bản mới.
- Đổi luật chung: sửa `.agents/rules/dcna-00-core.md`, giữ ngắn. Mọi rule "luôn bật" dùng chung giới hạn khoảng 20 000 token mỗi lượt.
- Thêm skill: tạo `.agents/skills/dcna-<tên>/SKILL.md` có `name` và `description` (mô tả khi nào dùng và khi nào không).
