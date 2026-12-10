# Kronos Wii U: building

You need Docker. From the repo root:

```
docker build -t kronos-wiiu wiiu
wiiu/build-core.sh wiiu GX2=1 STRICT_FP=1 KR_RELEASE=1
wiiu/build-player.sh KR_RELEASE=1
```
