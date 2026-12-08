"""
Studio One Mod Framework — Skin Registry & Build-time Composer

核心能力：
1. 插槽合成（Slot Injection）：多个 Mod 向同一宿主面板（如 EditingOptionsContent /
   MusicEditorInspectorContent / MusicScalePanelContent / ColorSchemeOption.Score）
   声明插槽贡献时，按 priority 确定性合并为单一原生 Overlay，彻底消除 CCL 单源覆写冲突。
2. 独占冲突检测（Exclusive Overlay Guard）：若两个 Mod 声明独占同一个宿主 target，构建期直接报错拦截。
3. 符号命名冲突检测：检查所有 Mod 贡献的 ShapeImage / Shape / Style / Form 名称唯一性。
4. 原生主题保护：严格禁止 <Import url="@fenderbase"/>，确保不污染宿主深色主题解析链。
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import re
import xml.etree.ElementTree as ET
from xml.sax.saxutils import escape


SLOT_TO_SHELL = {
    "music_scale_panel": "music_scale_panel",
    "music_editor_inspector.scale": "music_editor_inspector",
    "music_editor_inspector.bottom": "music_editor_inspector",
    "music_tracklist_header": "music_tracklist_header",
    "color_scheme_score": "color_scheme_score",
    "editing_options": "editing_options",
}


def _build_mod_manager_slot_xml(mod_specs: list[dict], lang: str) -> str:
    """根据已发现的 mods/*/mod.json 自动生成原生 CheckBox 启停/卸载列表（零硬编码）。"""
    if not mod_specs:
        return ""
    rows: list[str] = []
    for idx in range(0, len(mod_specs), 2):
        pair = mod_specs[idx : idx + 2]
        items: list[str] = []
        for spec in pair:
            mod_id = spec["id"]
            param_name = "modEnabled_" + mod_id.replace("-", "_")
            has_native = bool(spec.get("native", {}).get("sources"))
            if lang == "zh":
                label = spec.get("localizedNameZh", spec.get("name", mod_id))
                tip = (
                    f"启用或关闭卸载 {label}（关闭后立即物理移除其全部 Native Hook，零性能开销）"
                    if has_native
                    else f"启用或停用 {label} 脚本功能"
                )
            else:
                label = spec.get("name", mod_id)
                tip = (
                    f"Enable or unload {label} (disabling immediately removes all its Native Hooks with zero overhead)"
                    if has_native
                    else f"Enable or disable {label} script features"
                )
            items.append(
                f'  <CheckBox name="{escape(param_name)}" title="{escape(label)}" '
                f'tooltip="{escape(tip)}" sizelimits="200,-1,-1,-1"/>'
            )
        rows.append(
            '<Horizontal margin="0" spacing="12" attach="left right">\n'
            + "\n".join(items)
            + "\n  <Space attach=\"left right\"/>\n</Horizontal>"
        )
    return "\n".join(rows)


class SkinConflictError(RuntimeError):
    """构建期 Skin Overlay 或符号名冲突错误。"""


@dataclass
class SlotContribution:
    mod_id: str
    slot: str
    priority: int
    en_xml: str
    zh_xml: str


@dataclass
class ExclusiveOverlayDecl:
    mod_id: str
    target: str
    source: str


def _inner_xml_list(parent: ET.Element) -> list[str]:
    return [ET.tostring(child, encoding="unicode").strip() for child in list(parent)]


def _check_symbol_uniqueness(
    section_name: str,
    elements: list[ET.Element],
    owner_map: dict[str, str],
    mod_id: str,
) -> None:
    for el in elements:
        name = el.attrib.get("name")
        if not name:
            continue
        prev = owner_map.get(name)
        if prev is not None:
            raise SkinConflictError(
                f"Skin {section_name} 符号冲突: '{name}' 同时由 Mod '{prev}' 与 '{mod_id}' 定义"
            )
        owner_map[name] = mod_id


def compose_skin(shells_path: Path, mod_specs: list[dict]) -> str:
    shells_root = ET.parse(shells_path).getroot()

    imports_seen: list[str] = []
    resources_blocks: list[str] = []
    shapes_blocks: list[str] = []
    styles_blocks: list[str] = []
    forms_blocks: list[str] = []

    resource_owners: dict[str, str] = {}
    shape_owners: dict[str, str] = {}
    style_owners: dict[str, str] = {}
    form_owners: dict[str, str] = {}

    # 1. 加载框架公共基础 Resources / Shapes / Forms
    common_resources = shells_root.find("CommonResources")
    if common_resources is not None:
        _check_symbol_uniqueness("Resource", list(common_resources), resource_owners, "framework.core")
        resources_blocks.extend(_inner_xml_list(common_resources))

    common_shapes = shells_root.find("CommonShapes")
    if common_shapes is not None:
        _check_symbol_uniqueness("Shape", list(common_shapes), shape_owners, "framework.core")
        shapes_blocks.extend(_inner_xml_list(common_shapes))

    common_styles = shells_root.find("CommonStyles")
    if common_styles is not None:
        _check_symbol_uniqueness("Style", list(common_styles), style_owners, "framework.core")
        styles_blocks.extend(_inner_xml_list(common_styles))

    common_forms = shells_root.find("CommonForms")
    if common_forms is not None:
        _check_symbol_uniqueness("Form", list(common_forms), form_owners, "framework.core")
        forms_blocks.extend(_inner_xml_list(common_forms))

    # 2. 收集全部 Mod 的 Skin 片段、插槽贡献与独占 Overlay
    slot_contribs: dict[str, list[SlotContribution]] = {}
    exclusive_overlays: dict[str, ExclusiveOverlayDecl] = {}

    for spec in mod_specs:
        mod_id = spec["id"]
        mod_dir = Path(spec["_dir"])
        skin_cfg = spec.get("skin")
        if not skin_cfg:
            continue

        # 2a. 合并碎片文件（Resources / Shapes / Styles / Forms / Imports）
        for rel_frag in skin_cfg.get("fragments", []):
            frag_path = mod_dir / rel_frag
            frag_text = frag_path.read_text(encoding="utf-8")
            if "@fenderbase" in frag_text.lower():
                raise SkinConflictError(
                    f"Mod '{mod_id}' 的 Skin 片段 '{rel_frag}' 禁止引用 @fenderbase（会破坏宿主深色主题）！"
                )
            frag_root = ET.fromstring(frag_text)

            imp_node = frag_root.find("Imports")
            if imp_node is not None:
                for child in imp_node:
                    url = child.attrib.get("url", "")
                    if url.lower() == "@fenderbase":
                        raise SkinConflictError(f"Mod '{mod_id}' 禁止 <Import url=\"@fenderbase\"/>")
                    if url and url not in imports_seen:
                        imports_seen.append(url)

            res_node = frag_root.find("Resources")
            if res_node is not None:
                _check_symbol_uniqueness("Resource", list(res_node), resource_owners, mod_id)
                resources_blocks.extend(_inner_xml_list(res_node))

            shp_node = frag_root.find("Shapes")
            if shp_node is not None:
                _check_symbol_uniqueness("Shape", list(shp_node), shape_owners, mod_id)
                shapes_blocks.extend(_inner_xml_list(shp_node))

            sty_node = frag_root.find("Styles")
            if sty_node is not None:
                _check_symbol_uniqueness("Style", list(sty_node), style_owners, mod_id)
                styles_blocks.extend(_inner_xml_list(sty_node))

            frm_node = frag_root.find("Forms")
            if frm_node is not None:
                _check_symbol_uniqueness("Form", list(frm_node), form_owners, mod_id)
                forms_blocks.extend(_inner_xml_list(frm_node))

        # 2b. 收集插槽注入贡献
        for slot_decl in skin_cfg.get("slots", []):
            slot_name = slot_decl["slot"]
            if slot_name not in SLOT_TO_SHELL:
                raise SkinConflictError(f"Mod '{mod_id}' 引用了未注册的 Skin 插槽: '{slot_name}'")
            en_xml = (mod_dir / slot_decl["en"]).read_text(encoding="utf-8").strip()
            zh_xml = (mod_dir / slot_decl["zh"]).read_text(encoding="utf-8").strip()
            if "@fenderbase" in en_xml.lower() or "@fenderbase" in zh_xml.lower():
                raise SkinConflictError(f"Mod '{mod_id}' 的插槽 '{slot_name}' 禁止引用 @fenderbase")
            slot_contribs.setdefault(slot_name, []).append(
                SlotContribution(
                    mod_id=mod_id,
                    slot=slot_name,
                    priority=int(slot_decl.get("priority", 100)),
                    en_xml=en_xml,
                    zh_xml=zh_xml,
                )
            )

        # 2c. 收集独占 Overlay（构建期检测冲突）
        for exc in skin_cfg.get("exclusiveOverlays", []):
            target = exc["target"].strip()
            source = exc["source"].strip()
            if target in exclusive_overlays:
                prev = exclusive_overlays[target]
                raise SkinConflictError(
                    f"Skin 独占 Overlay 冲突: 宿主目标 '{target}' 同时被 Mod '{prev.mod_id}' ({prev.source}) "
                    f"与 '{mod_id}' ({source}) 独占声明！"
                )
            exclusive_overlays[target] = ExclusiveOverlayDecl(mod_id=mod_id, target=target, source=source)

    # 3. 检查哪些共享 Shell 被插槽激活，并检验不与独占 Overlay 冲突
    active_shells: set[str] = set()
    if mod_specs:
        # 只要安装了任意 Mod，均激活选项->高级->编辑中的框架总控与 Mod 开关/卸载面板
        active_shells.add("editing_options")
    for slot_name, items in slot_contribs.items():
        if items:
            active_shells.add(SLOT_TO_SHELL[slot_name])
            items.sort(key=lambda c: (c.priority, c.mod_id))

    overlays_lines: list[str] = []
    shell_forms_blocks: list[str] = []

    for shell_el in shells_root.findall("Shell"):
        shell_id = shell_el.attrib["id"]
        target = shell_el.attrib["target"]
        if shell_id not in active_shells:
            continue
        if target in exclusive_overlays:
            prev = exclusive_overlays[target]
            raise SkinConflictError(
                f"Skin Overlay 冲突: 宿主目标 '{target}' 既有插槽贡献（shell={shell_id}），"
                f"又被 Mod '{prev.mod_id}' 声明为 exclusiveOverlay！"
            )

        form_name = shell_el.attrib["formName"]
        form_style = shell_el.attrib.get("formStyle", "")
        form_attach = shell_el.attrib.get("formAttach", "")
        form_width = shell_el.attrib.get("formWidth", "")
        form_size_limits = shell_el.attrib.get("formSizeLimits", "")
        form_options = shell_el.attrib.get("formOptions", "")
        variant_attach = shell_el.attrib.get("variantAttach", "all")

        form_attrs = f'name="{form_name}"'
        if form_width:
            form_attrs += f' width="{form_width}"'
        if form_size_limits:
            form_attrs += f' sizelimits="{form_size_limits}"'
        if form_options:
            form_attrs += f' options="{form_options}"'
        if form_style:
            form_attrs += f' style="{form_style}"'
        if form_attach:
            form_attrs += f' attach="{form_attach}"'

        wrapper_form = (
            f'<Form {form_attrs}>\n'
            f'  <Variant name="object://StudioOneModFramework/langZh" attach="{variant_attach}">\n'
            f'    <View name="{form_name}En" attach="{variant_attach}"/>\n'
            f'    <View name="{form_name}Zh" attach="{variant_attach}"/>\n'
            f'  </Variant>\n'
            f'</Form>'
        )

        en_form_el = shell_el.find("En/Form")
        zh_form_el = shell_el.find("Zh/Form")
        assert en_form_el is not None and zh_form_el is not None
        en_raw = ET.tostring(en_form_el, encoding="unicode")
        zh_raw = ET.tostring(zh_form_el, encoding="unicode")

        # 替换插槽占位符
        for slot_name, mapped_shell in SLOT_TO_SHELL.items():
            if mapped_shell != shell_id:
                continue
            contribs = slot_contribs.get(slot_name, [])
            en_joined = "\n".join(c.en_xml for c in contribs)
            zh_joined = "\n".join(c.zh_xml for c in contribs)
            en_raw = en_raw.replace(f"<!-- @SOMF_SLOT:{slot_name}.en -->", en_joined)
            zh_raw = zh_raw.replace(f"<!-- @SOMF_SLOT:{slot_name}.zh -->", zh_joined)

        # ElementTree 解析时注释可能被剥离，采用原始文本占位替换兜底（确保精准）
        shell_forms_blocks.append(wrapper_form)
        shell_forms_blocks.append(en_raw)
        shell_forms_blocks.append(zh_raw)

        overlays_lines.append(f'    <Overlay target="skin://hostapp/{target}" source="{form_name}"/>')
        overlays_lines.append(f'    <Overlay target="skin://studioapp/{target}" source="{form_name}"/>')

    # 注意：上面 ET.parse 默认会丢弃 XML 注释，因此对活跃 Shell 从原始文件正则提取 <En>/<Zh> 块保证占位符生效！
    raw_shells_text = shells_path.read_text(encoding="utf-8")
    shell_forms_blocks = _render_active_shells_preserving_slots(
        raw_shells_text, shells_root, active_shells, slot_contribs, mod_specs
    )

    # 4. 注入独占 Overlay 声明
    for target, decl in exclusive_overlays.items():
        if decl.source not in form_owners:
            raise SkinConflictError(
                f"Mod '{decl.mod_id}' 的 exclusiveOverlay 引用了不存在的 Form: '{decl.source}'"
            )
        overlays_lines.append(f'    <Overlay target="skin://hostapp/{target}" source="{decl.source}"/>')
        overlays_lines.append(f'    <Overlay target="skin://studioapp/{target}" source="{decl.source}"/>')

    # 4b. 自动为框架与各 Mod 的 EditTask 命令生成 ClassIcon 资源与 Overlay
    # 注：Studio Pro 宿主在查找 ClassIcon:EditTask:<subCat>:<name> 前会将命令名中的 '/' 替换为 '-'
    icon_entries: list[tuple[str, str, str]] = [
        ("MusicEdit", "Studio One Mod Framework: Toggle All Mods (Unload Hooks)", "SomfIconFrameworkMaster"),
    ]
    for spec in mod_specs:
        for cmd in spec.get("commands", []):
            icon_shape = cmd.get("icon")
            if not icon_shape:
                continue
            sub_cat = cmd.get("subCategory", "MusicEdit")
            icon_entries.append((sub_cat, cmd["name"], icon_shape))

    for sub_cat, raw_name, icon_shape in icon_entries:
        if icon_shape not in shape_owners:
            raise SkinConflictError(
                f"命令 '{raw_name}' 引用了不存在的图标 Shape: '{icon_shape}'"
            )
        sanitized = raw_name.replace("/", "-")
        icon_key = f"ClassIcon:EditTask:{sub_cat}:{sanitized}"
        if icon_key in resource_owners:
            continue
        resource_owners[icon_key] = "framework.cmdicon"
        ek = escape(icon_key)
        es = escape(icon_shape)
        resources_blocks.append(f'<ShapeImage name="{ek}" url="{es}"/>')
        overlays_lines.append(f'    <Overlay target="skin://hostapp/{ek}" source="{ek}"/>')
        overlays_lines.append(f'    <Overlay target="skin://studioapp/{ek}" source="{ek}"/>')

    # 5. 拼装最终 skin.xml
    parts: list[str] = [
        '<?xml version="1.0" encoding="UTF-8"?>',
        '<!-- Generated by Studio One Mod Framework SkinComposer — DO NOT EDIT MANUALLY -->',
        '<Skin>',
        '  <Externals>',
        '    <External name="@Main.*"/>',
        '    <External name="Standard.*"/>',
        '    <External name="PresonusUI"/>',
        '    <External name="StandardUI"/>',
        '  </Externals>',
    ]

    if imports_seen:
        parts.append('  <Imports>')
        for url in imports_seen:
            parts.append(f'    <Import url="{url}"/>')
        parts.append('  </Imports>')

    if resources_blocks:
        parts.append('  <Resources>')
        parts.extend(f'    {b}' for b in resources_blocks)
        parts.append('  </Resources>')

    if shapes_blocks:
        parts.append('  <Shapes>')
        parts.extend(f'    {b}' for b in shapes_blocks)
        parts.append('  </Shapes>')

    if styles_blocks:
        parts.append('  <Styles>')
        parts.extend(f'    {b}' for b in styles_blocks)
        parts.append('  </Styles>')

    if overlays_lines:
        parts.append('  <Overlays>')
        parts.extend(overlays_lines)
        parts.append('  </Overlays>')

    parts.append('  <Forms>')
    parts.extend(f'    {b}' for b in shell_forms_blocks)
    parts.extend(f'    {b}' for b in forms_blocks)
    parts.append('  </Forms>')
    parts.append('</Skin>\n')

    final_xml = "\n".join(parts)

    # 6. 终态强校验：XML 语法合法性 + 绝对不含 @fenderbase + 无残留占位符
    if "@fenderbase" in final_xml.lower():
        raise SkinConflictError("终态 skin.xml 意外包含禁止的 @fenderbase！")
    if "@SOMF_SLOT:" in final_xml:
        raise SkinConflictError("终态 skin.xml 存在未替换的 @SOMF_SLOT 占位符！")
    ET.fromstring(final_xml)
    return final_xml


def _render_active_shells_preserving_slots(
    raw_shells_text: str,
    shells_root: ET.Element,
    active_shells: set[str],
    slot_contribs: dict[str, list[SlotContribution]],
    mod_specs: list[dict],
) -> list[str]:
    blocks: list[str] = []
    for shell_el in shells_root.findall("Shell"):
        shell_id = shell_el.attrib["id"]
        if shell_id not in active_shells:
            continue

        form_name = shell_el.attrib["formName"]
        form_style = shell_el.attrib.get("formStyle", "")
        form_attach = shell_el.attrib.get("formAttach", "")
        form_width = shell_el.attrib.get("formWidth", "")
        form_size_limits = shell_el.attrib.get("formSizeLimits", "")
        form_options = shell_el.attrib.get("formOptions", "")
        variant_attach = shell_el.attrib.get("variantAttach", "all")

        form_attrs = f'name="{form_name}"'
        if form_width:
            form_attrs += f' width="{form_width}"'
        if form_size_limits:
            form_attrs += f' sizelimits="{form_size_limits}"'
        if form_options:
            form_attrs += f' options="{form_options}"'
        if form_style:
            form_attrs += f' style="{form_style}"'
        if form_attach:
            form_attrs += f' attach="{form_attach}"'

        wrapper_form = (
            f'<Form {form_attrs}>\n'
            f'  <Variant name="object://StudioOneModFramework/langZh" attach="{variant_attach}">\n'
            f'    <View name="{form_name}En" attach="{variant_attach}"/>\n'
            f'    <View name="{form_name}Zh" attach="{variant_attach}"/>\n'
            f'  </Variant>\n'
            f'</Form>'
        )
        blocks.append(wrapper_form)

        m_shell = re.search(
            rf'<Shell\b[^>]*\bid="{re.escape(shell_id)}"[^>]*>(.*?)</Shell>',
            raw_shells_text,
            flags=re.DOTALL,
        )
        if not m_shell:
            raise SkinConflictError(f"无法在 shells.xml 定位 Shell '{shell_id}'")
        shell_body = m_shell.group(1)

        for lang_tag in ("En", "Zh"):
            m_lang = re.search(rf'<{lang_tag}>(.*?)</{lang_tag}>', shell_body, flags=re.DOTALL)
            if not m_lang:
                raise SkinConflictError(f"Shell '{shell_id}' 缺少 <{lang_tag}> 块")
            content = m_lang.group(1).strip()
            lang_key = lang_tag.lower()
            content = content.replace(
                f"<!-- @SOMF_SLOT:mod_manager.{lang_key} -->",
                _build_mod_manager_slot_xml(mod_specs, lang_key),
            )
            for slot_name, mapped_shell in SLOT_TO_SHELL.items():
                if mapped_shell != shell_id:
                    continue
                contribs = slot_contribs.get(slot_name, [])
                injected = "\n".join(c.en_xml if lang_key == "en" else c.zh_xml for c in contribs)
                content = content.replace(f"<!-- @SOMF_SLOT:{slot_name}.{lang_key} -->", injected)
            blocks.append(content)

    return blocks
