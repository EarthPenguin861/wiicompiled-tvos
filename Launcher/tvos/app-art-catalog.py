#!/usr/bin/env python3
"""Lays out an Xcode asset catalog for the tvOS app icon and Top Shelf images.

usage: app-art-catalog.py ART_DIR OUT.xcassets

ART_DIR holds your own pictures (they are never part of the repository):
  icon-1x-back.png  icon-1x-middle.png  icon-1x-front.png    400x240, the layered home-screen icon
  icon-2x-back.png  icon-2x-middle.png  icon-2x-front.png    800x480 (middle is optional; at least
                                                             back and front: tvOS tilts the layers
                                                             at different depths when highlighted)
  topshelf-1x.png       1920x720   topshelf-2x.png       3840x1440   Top Shelf banner
  topshelf-wide-1x.png  2320x720   topshelf-wide-2x.png  4640x1440   Top Shelf banner (wide)

build-tvos.command --app-art ART_DIR compiles the catalog with actool into the app.
"""
import json
import os
import shutil
import sys

BRAND = "App Icon & Top Shelf Image.brandassets"
INFO = {"author": "xcode", "version": 1}


def write_json(path, value):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        json.dump(value, f, indent=2)


def imageset(directory, images):
    """images: list of (source path, scale)."""
    entries = []
    for source, scale in images:
        name = os.path.basename(source)
        os.makedirs(directory, exist_ok=True)
        shutil.copyfile(source, os.path.join(directory, name))
        entries.append({"filename": name, "idiom": "tv", "scale": scale})
    write_json(os.path.join(directory, "Contents.json"), {"images": entries, "info": INFO})


def main(art, out):
    def need(name):
        path = os.path.join(art, name)
        if not os.path.isfile(path):
            sys.exit(f"app-art-catalog: missing {path}")
        return path

    if os.path.exists(out):
        shutil.rmtree(out)
    write_json(os.path.join(out, "Contents.json"), {"info": INFO})
    brand = os.path.join(out, BRAND)

    # Icon: front to back; the middle layer is optional.
    layers = [layer for layer in ("front", "middle", "back")
              if layer != "middle" or os.path.isfile(os.path.join(art, "icon-1x-middle.png"))]
    stack = os.path.join(brand, "App Icon.imagestack")
    for layer in layers:
        layer_dir = os.path.join(stack, f"{layer.capitalize()}.imagestacklayer")
        write_json(os.path.join(layer_dir, "Contents.json"), {"info": INFO})
        imageset(os.path.join(layer_dir, "Content.imageset"),
                 [(need(f"icon-1x-{layer}.png"), "1x"), (need(f"icon-2x-{layer}.png"), "2x")])
    write_json(os.path.join(stack, "Contents.json"),
               {"info": INFO, "layers": [{"filename": f"{layer.capitalize()}.imagestacklayer"} for layer in layers]})

    imageset(os.path.join(brand, "Top Shelf Image.imageset"),
             [(need("topshelf-1x.png"), "1x"), (need("topshelf-2x.png"), "2x")])
    imageset(os.path.join(brand, "Top Shelf Image Wide.imageset"),
             [(need("topshelf-wide-1x.png"), "1x"), (need("topshelf-wide-2x.png"), "2x")])

    write_json(os.path.join(brand, "Contents.json"), {
        "assets": [
            {"filename": "App Icon.imagestack", "idiom": "tv", "role": "primary-app-icon", "size": "400x240"},
            {"filename": "Top Shelf Image.imageset", "idiom": "tv", "role": "top-shelf-image", "size": "1920x720"},
            {"filename": "Top Shelf Image Wide.imageset", "idiom": "tv", "role": "top-shelf-image-wide",
             "size": "2320x720"},
        ],
        "info": INFO,
    })


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
