# 公式の postgres イメージに textsearch_ja を組み込む例。
#
# リポジトリのルートをビルドコンテキストにして実行する:
#
#   docker build -f examples/Dockerfile -t postgres-textsearch-ja .
#
# PostgreSQL のメジャーバージョンを変える場合:
#
#   docker build -f examples/Dockerfile --build-arg PG_MAJOR=18 -t postgres-textsearch-ja:18 .
#
# 拡張はデータベースごとに有効化する:
#
#   CREATE EXTENSION textsearch_ja;

ARG PG_MAJOR=17

# ---- ビルド用ステージ ----
# コンパイラやヘッダはここにだけ入れ、最終イメージには持ち込まない。
FROM postgres:${PG_MAJOR} AS build

# PG_MAJOR は postgres イメージが環境変数として持っている値を使う。
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
        build-essential libmecab-dev "postgresql-server-dev-${PG_MAJOR}" \
 && rm -rf /var/lib/apt/lists/*

COPY . /src
WORKDIR /src
RUN make && make install DESTDIR=/out

# ---- 最終イメージ ----
FROM postgres:${PG_MAJOR}

# 実行時に必要なのは MeCab 本体と UTF-8 の辞書だけ。
RUN apt-get update \
 && apt-get install -y --no-install-recommends mecab mecab-ipadic-utf8 \
 && rm -rf /var/lib/apt/lists/*

# make install が配置したファイル(共有ライブラリ、JIT 用ビットコード、拡張の SQL と control)。
COPY --from=build /out/ /
