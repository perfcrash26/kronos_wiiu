# Kronos Wii U: building

You need Docker. From the repo root:

```
docker build -t kronos-wiiu wiiu
wiiu/build-core.sh wiiu GX2=1 STRICT_FP=1 KR_RELEASE=1
wiiu/build-player.sh KR_RELEASE=1
```

GX2=1 builds gxcore (gxlab branch `lib`) from its copy in `wiiu/gxcore` (the commit in `wiiu/gxcore.pin`);
`GXCORE_DIR=<checkout>` builds against a gxlab checkout at that commit instead.
After a shader change, `wiiu/video/shaders/build-gsh.sh` rewrites `wiiu/video/gxr_gsh.c`.
