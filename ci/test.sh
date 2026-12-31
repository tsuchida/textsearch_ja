#!/bin/bash
#
# 公式の postgres:<メジャー番号> Docker イメージの中で textsearch_ja をビルドし、
# 回帰テストを実行する。.github/workflows/ci.yml から呼ばれる。
#
# 手元で実行する場合(リポジトリのルートで):
#
#   docker run --rm -v "$PWD:/src:ro" postgres:17 bash /src/ci/test.sh
#
# 辞書は IPA辞書を使う。UniDic で実行する場合は DICT を指定する:
#
#   docker run --rm -e DICT=unidic -v "$PWD:/src:ro" postgres:17 bash /src/ci/test.sh
#
# /src は読み取り専用でよい。ビルドはコンテナ内の /build にコピーして行う。

set -euo pipefail

: "${PG_MAJOR:?公式の postgres Docker イメージの中で実行してください}"
: "${DICT:=ipadic}"

echo "::group::依存パッケージのインストール"
export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y \
    build-essential mecab libmecab-dev mecab-ipadic-utf8 \
    "postgresql-server-dev-${PG_MAJOR}"
case "$DICT" in
    ipadic)
        ;;
    unidic)
        # パッケージは辞書のソースも含めて約 5GB あるため、解析に使うファイルだけを取り出す。
        (cd /tmp && apt-get download unidic-mecab)
        mkdir /tmp/unidic
        dpkg-deb --fsys-tarfile /tmp/unidic-mecab_*.deb | tar -x -C /tmp/unidic \
            ./var/lib/mecab/dic/unidic ./usr/share/mecab/dic/unidic/dicrc
        rm /tmp/unidic-mecab_*.deb
        # dicrc はシンボリックリンクなので、実体に置き換える。
        mv -f /tmp/unidic/usr/share/mecab/dic/unidic/dicrc /tmp/unidic/var/lib/mecab/dic/unidic/
        echo "dicdir = /tmp/unidic/var/lib/mecab/dic/unidic" > /etc/mecabrc
        ;;
    *)
        echo "DICT には ipadic か unidic を指定してください: ${DICT}" >&2
        exit 1
        ;;
esac
# 回帰テストを日本語ロケールでも実行するために用意する。
localedef -i ja_JP -c -f UTF-8 -A /usr/share/locale/locale.alias ja_JP.UTF-8
echo "::endgroup::"

pg_config --version
mecab --version

cp -a /src /build
cd /build

echo "::group::ビルド"
make 2>&1 | tee /tmp/make.log
if grep -q 'warning:' /tmp/make.log; then
    echo "::endgroup::"
    echo "コンパイル時に警告が出ています。" >&2
    exit 1
fi
make install
echo "::endgroup::"

# pg_regress は results/ などをソースツリーに書き込むので、postgres ユーザーに渡す。
chown -R postgres /build

# 照合順序によって結果が変わらないことを確かめるため、複数のロケールで実行する。
status=0
for locale in en_US.utf8 C ja_JP.UTF-8; do
    echo "::group::回帰テスト (locale=${locale})"
    data=$(gosu postgres mktemp -d)
    gosu postgres initdb -D "$data" --locale="$locale" -E UTF8 > /dev/null
    gosu postgres pg_ctl -D "$data" -l "$data/server.log" -w start \
        -o "-c listen_addresses='' -c unix_socket_directories=/tmp" > /dev/null
    # 期待値は辞書ごとにあり、どれかと一致すれば成功になる。意図した辞書で実行したことも確かめる。
    if gosu postgres env PGHOST=/tmp make installcheck &&
        grep -q "^ system | ${DICT} " results/dictionary.out; then
        echo "::endgroup::"
    else
        echo "::endgroup::"
        echo "回帰テストが失敗しました (locale=${locale})。" >&2
        cat regression.diffs >&2 || true
        status=1
    fi
    gosu postgres pg_ctl -D "$data" -m fast -w stop > /dev/null
done

exit "$status"
