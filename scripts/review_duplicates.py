"""Report likely duplicate question stems without modifying the bank."""
import argparse
import json
from pathlib import Path
import re
import unicodedata


def normalize(value):
    return "".join(c for c in unicodedata.normalize("NFKC", value).casefold()
                   if not c.isspace() and not unicodedata.category(c).startswith("P"))


def grams(stem):
    return {stem[i:i + 3] for i in range(len(stem) - 2)}


def review(bank):
    items = []
    for path in sorted(bank.glob("*.json")):
        match = re.fullmatch(r"(choice|completion|info)_(\d+)\.json", path.name)
        if not match:
            continue
        row = json.loads(path.read_text(encoding="utf-8-sig"))
        if not isinstance(row, dict) or not isinstance(row.get("content"), str):
            raise ValueError(f"Invalid question: {path}")
        stem = normalize(row["content"])
        if stem:
            items.append(({"type": match[1], "id": int(match[2]), "content": row["content"]},
                          stem, grams(stem)))

    pairs = []
    for i, (left, stem, left_grams) in enumerate(items):
        for j in range(i):
            right, other_stem, right_grams = items[j]
            if stem == other_stem:
                reason, similarity = "same_normalized_stem", 1.0
            elif left_grams and right_grams:
                similarity = len(left_grams & right_grams) / len(left_grams | right_grams)
                if similarity < 0.8:
                    continue
                reason = "similar_stem"
            else:
                continue
            pairs.append({"items": [right, left], "reason": reason,
                          "similarity": round(similarity, 4)})
    return {"scanned": len(items), "pairs": pairs}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bank", type=Path)
    args = parser.parse_args()
    if not args.bank.is_dir():
        parser.error("bank must be a directory")
    try:
        print(json.dumps(review(args.bank), ensure_ascii=True, indent=2))
    except (OSError, ValueError) as exc:
        parser.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()
