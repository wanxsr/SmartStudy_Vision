# ===== 共用工具：从源码抽取真实函数，供离屏 harness 编译 =====
# 目的：自测校验的必须是 src 里那份真实实现，而不是另抄的一份拷贝。
# 用法：source 本文件后调用 extract_fn。
#   extract_fn <源文件> <起始行正则>   → 从匹配行起，到第一个行首 '}' 结束
extract_fn() { # $1=文件 $2=起始行正则
    awk -v re="$2" '{
        if (!capturing && !done) { if ($0 ~ re) { capturing=1; print } next }
        if (capturing) { print; if ($0 ~ /^}$/) { capturing=0; done=1 } }
    }' "$1"
}
