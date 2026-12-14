# textsearch_ja

MeCab による形態素解析を使った、PostgreSQL 用の日本語全文検索拡張です。

このリポジトリは個人がメンテナンスしている非公式フォークです。
NTT および oknj 氏とは関係がなく、無保証です。

## 由来

1. 本家: NTT OSS センターによる pgFoundry のプロジェクト。最終リリースは 9.0.0。pgFoundry は閉鎖済み。
2. oknj フォーク: `github.com/oknj/textsearch_ja`(2014〜2018 年)。PostgreSQL 9.1 以降と
   `CREATE EXTENSION` に対応。このリポジトリは GitHub から削除されている。
3. このフォーク: oknj フォークの全履歴を Software Heritage から復元したもの。
   - スナップショット: `swh:1:snp:ab2b69424ad325d634120a3860b087df8e4c19d7`
   - 復元したコミット、ブランチ、タグは書き換えていない。新しい変更は `master` の上に積む。

## 動作確認

2026-12 時点で、Docker の `postgres:17` / `18` / `19`(Debian trixie、arm64)で
ビルドと基本動作(`CREATE EXTENSION`、分かち書き、GIN インデックス検索)を確認している。
同梱の回帰テストも同じ環境で通る。手元では、リポジトリのルートで次のコマンドを実行する。

    docker run --rm -v "$PWD:/src:ro" postgres:17 bash /src/ci/test.sh

## ビルド

必要なパッケージ(Debian): `build-essential` `mecab` `libmecab-dev` `mecab-ipadic-utf8`
`postgresql-server-dev-<メジャー番号>`

    make && make install

    CREATE EXTENSION textsearch_ja;
    SELECT to_tsvector('pg_catalog.japanese', '今日は東京都で会議を行いました');

拡張バージョン `9.6` で作成済みのデータベースは、次の文で `42` に更新できる(中身の変更はない)。

    ALTER EXTENSION textsearch_ja UPDATE;

## 使い方

`doc/textsearch_ja.html`(本家のドキュメント)を参照。

## ライセンス

`COPYRIGHT.textsearch_ja`(BSD 3 条項、NTT)と `debian/copyright`(PostgreSQL ライセンスと記載)を参照。
両者の表記には食い違いがあるが、元のまま残している。
