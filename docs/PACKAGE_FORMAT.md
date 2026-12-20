# Responder 题库包格式规范（`.zip`，`schema_version: 1`）

本文档定义 Responder 用于异地协作汇总、跨机迁移与多媒体题库批量导入导出的标准 `.zip` 题库包格式。旧版 `.txt` 格式仅作纯文本向后兼容，不支持图片/音频、草稿状态、`uid` 与署名。

## 1. ZIP 目录结构

```text
responder-bank.zip
├── manifest.json
└── media/
    ├── <sha256>.png
    ├── <sha256>.jpg
    └── <sha256>.mp3
```

- 仅允许根目录 `manifest.json`、可选目录项 `media/` 以及 `media/<sha256>.<ext>` 媒体文件。
- 严禁绝对路径、盘符（`C:`）、反斜杠 `\`、`.`/`..` 路径段、符号链接、加密条目或重复条目名。
- 媒体文件名必须满足 `^[0-9a-f]{64}\.(png|jpg|jpeg|webp|gif|mp3|wav|ogg|m4a)$`（上传与导出统一将 `.jpeg` 归一化为 `.jpg`），且文件内容必须同时通过扩展名白名单、文件魔数与真实 SHA-256 校验（明确禁止 SVG/HTML/XML）。

## 2. `manifest.json` 结构

```json
{
  "schema_version": 1,
  "exported_at": "2026-12-19T14:20:00Z",
  "exporter": "Alice",
  "notes": "初赛第一批题目",
  "media": [
    {
      "filename": "<64-hex>.jpg",
      "sha256": "<64-hex>",
      "size": 123456,
      "ext": "jpg",
      "mime_type": "image/jpeg"
    }
  ],
  "questions": [
    {
      "uid": "11111111-1111-4111-8111-111111111111",
      "type": 0,
      "level": 2,
      "status": "ready",
      "content": "请识别下图中的设备",
      "answer": "A",
      "options": ["", "示波器", "万用表", "频谱仪"],
      "option_images": ["<64-hex>.jpg", "", "", ""],
      "tags": ["电子"],
      "author": "Alice",
      "updated_by": "Alice",
      "notes": "内部复核备注（大屏不展示）",
      "image": "<64-hex>.jpg",
      "audio": "",
      "audio_start": 0,
      "audio_end": 0
    }
  ]
}
```

### 字段说明

| 字段 | 必填 | 说明 |
|---|---|---|
| `schema_version` | 是 | 当前固定为 `1` |
| `exported_at` | 否 | ISO-8601 UTC 时间戳 |
| `exporter` / `notes` | 否 | 导出人昵称与备注 |
| `media` | 否 | 媒体清单，若填写则会额外核对 `size` 与 `sha256` |
| `questions` | 是 | 题目数组（**不包含**运行期 `used` 字段，导入时一律按未使用处理） |

单题字段：

- `uid`（可选，≤ 64 字节）：跨端唯一不可变标识；导出无 `uid` 的存量题时按内容哈希确定性生成 UUID 形态 ID。
- `type`（必填）：`0` = 选择题，`1` = 填空题，`2` = 信息题。
- `level`（可选，默认 `1`）：`0..3`（亦兼容别名 `complexity`）。
- `status`（可选，默认 `"ready"`）：`"ready"` | `"draft"`（草稿不进入比赛抽题池）。
- `content`（必填字段，可空字符串）：若绑定了 `image` 或 `audio`，允许为空（纯图/纯音题干）。
- `answer`（必填，非空）：答案文本。
- `options`（选择题必填，长度 4）与 `option_images`（可选，长度 4）：对应槽位有图片时允许空文本（纯图选项）。
- `info`（信息题必填，长度 4）：4 条非空线索文本。
- `image` / `audio`（可选）：引用 `media/<filename>` 中的裸文件名（不含 `media/` 前缀）。
- `audio_start` / `audio_end`（可选）：非负秒数；当 `audio_end > 0` 时必须满足 `audio_end > audio_start`。
- `tags`（可选）：最多 16 个、每个 ≤ 64 字节。
- `author` / `updated_by`（可选，≤ 64 字节）与 `notes`（可选，≤ 8192 字节，内部备注，大屏不展示）。

## 3. 安全阈值

- 上传方式：**4 MB 分片上传**（全局 `kMaxPayloadBytes = 8 MB` 不变），单包上限 **1 GB**。
- 解压防护：最大条目数 `50,000`、`manifest.json` ≤ `32 MB`、单文件解压上限 `64 MB`、单媒体按类型上限（图片 `10 MB` / 音频 `50 MB`）、总解压上限 `2 GB`；压缩比上限 `100:1` 应用于 `manifest.json`（> 1 MB），媒体条目由每类字节上限、总解压上限、魔数校验与真实 SHA-256 约束（静音 WAV 可合法超过 100:1）。

## 4. 合并导入规则（`merge`）

1. **新 `uid`（或无 `uid`）**：与本地及包内已有题目按 `content_hash`（题型 + 文本 + 答案 + 选项/线索 + 媒体 + 音频片段）判重，一致则跳过，否则追加导入。
2. **同 `uid` 且语义一致**（内容/媒体/难度/状态/标签/`notes` 均一致，忽略仅署名差异）：跳过。
3. **同 `uid` 且存在改动**：标记为**修订冲突**，由汇总人逐题选择：
   - `keep`（保留本地）
   - `overwrite`（用导入覆盖——当本地该题 `used == 1` 或题型不一致时**禁止覆盖**）
   - `save_as_new`（分配新 `uid` 另存为新题）

## 5. HTTP 接口一览

所有接口均要求登录态；所有 `POST` 接口均要求同源 CSRF 校验。

| 方法 | 路径 | 用途 |
|---|---|---|
| `POST` | `/main/problems/package/upload/init` | 初始化 `.zip` 分片上传（`{ filename, size, sha256? }`） |
| `POST` | `/main/problems/package/upload/chunk?upload_id=&index=` | 上传 4 MB 二进制分片 |
| `POST` | `/main/problems/package/upload/finalize` | 校验分片并立即执行只读 Dry-run 预校验 |
| `POST` | `/main/problems/package/inspect` | 对暂存 `package_id` 重新执行只读 Dry-run |
| `POST` | `/main/problems/package/merge` | 按 `resolutions` 原子合并导入（自动先备份） |
| `POST` | `/main/problems/package/abort` | 取消上传或删除暂存包 |
| `GET` | `/main/problems/package/export` | 导出 `.zip`（支持 `type`/`level`/`status`/`has_media`/`tag`/`author`/`q`/`exporter`/`notes` 筛选） |
