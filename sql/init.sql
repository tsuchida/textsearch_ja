SET client_min_messages = warning;
\set ECHO all
CREATE EXTENSION textsearch_ja;
SELECT extname, extversion, extnamespace::regnamespace AS schema
  FROM pg_extension
 WHERE extname = 'textsearch_ja';
\dx+ textsearch_ja
RESET client_min_messages;
