-- complain if script is sourced in psql, rather than via ALTER EXTENSION
\echo Use "ALTER EXTENSION textsearch_ja UPDATE TO '43'" to load this file. \quit

-- Same as the other functions, regardless of the schema of the extension.
SET search_path = public;

CREATE FUNCTION ja_dictionary_info(
        OUT type text,
        OUT format text,
        OUT filename text,
        OUT charset text,
        OUT words bigint)
    RETURNS SETOF record
    AS 'MODULE_PATHNAME'
    LANGUAGE 'c' STABLE STRICT;

-- It shows paths on the server.
REVOKE ALL ON FUNCTION ja_dictionary_info() FROM PUBLIC;
