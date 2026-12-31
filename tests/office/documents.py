"""Generate ordinary, macro-free Office files with visible navigation markers."""

import argparse
from pathlib import Path

from docx import Document
from docx.shared import Pt as WordPt
from pptx import Presentation
from pptx.dml.color import RGBColor
from pptx.util import Inches, Pt
from xlsxwriter import Workbook


def word(path: Path) -> None:
    document = Document()
    for page, season in enumerate(("春风", "夏雨", "秋叶", "冬雪"), 1):
        if page > 1:
            document.add_page_break()
        document.add_heading(f"ParallelWin   /   {page:02}", level=0)
        document.add_heading(f"文档阅读测试  ·  第 {page} 页", level=1)
        for row in range(1, 13):
            text = f"第 {row:02} 行    {season}    Windows 11 on Arm   {page:02} / 04"
            document.add_paragraph().add_run(text).font.size = WordPt(14)
    document.save(path)


def excel(path: Path) -> None:
    with Workbook(path) as book:
        sheet = book.add_worksheet("平行窗")
        sheet.set_column(0, 4, 24)
        bands = [
            book.add_format({"bg_color": color, "font_color": "#FFFFFF", "bold": True, "font_size": 18})
            for color in ("#296D8C", "#008765", "#A74913", "#735997")
        ]
        for row in range(160):
            sheet.set_row(row, 34)
            values = [f"第 {row + 1:03} 行", "ParallelWin", "表格阅读测试", row * 1000]
            sheet.write_row(row, 0, values, bands[(row // 10) % len(bands)])
        sheet.freeze_panes(0, 1)


def powerpoint(path: Path) -> None:
    deck = Presentation()
    pages = [("山川", (0, 83, 130)), ("森林", (32, 119, 77)), ("云霞", (139, 55, 33))]
    for page, (title, color) in enumerate(pages, 1):
        slide = deck.slides.add_slide(deck.slide_layouts[6])
        slide.background.fill.solid()
        slide.background.fill.fore_color.rgb = RGBColor(*color)
        for top, text, size in (
            (1.15, f"ParallelWin     /     {page:02}", 46),
            (3.10, f"幻灯片阅读测试  ·  {title}", 34),
            (5.50, "Windows 11   •   PowerPoint", 22),
        ):
            box = slide.shapes.add_textbox(Inches(0.77), Inches(top), Inches(9), Inches(1.15))
            paragraph = box.text_frame.paragraphs[0]
            paragraph.text = text
            paragraph.font.size = Pt(size)
            paragraph.font.color.rgb = RGBColor(255, 255, 255)
    deck.save(path)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    directory = parser.parse_args().output
    directory.mkdir(parents=True, exist_ok=True)
    word(directory / "PWRead.docx")
    excel(directory / "PWRead.xlsx")
    powerpoint(directory / "PWRead.pptx")


if __name__ == "__main__":
    main()
