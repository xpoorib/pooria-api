# demo.por — a scripted tour of the POORIA Language API, driven through
# the client library: the "language -> API -> database" chain end to end.
#
# Start the server first (fresh database for a deterministic transcript):
#   POR_API_PORT=8787 POR_API_DB=/tmp/api-demo.db por run api/server.por
# then run:
#   POR_API_BASE=http://127.0.0.1:8787 por run api/demo.por
use "client.por".
use System.
use Strings.

let base be System.env_or("POR_API_BASE", "http://127.0.0.1:8787").

let h be client.health(base).
let hd as Map[Any, Any] be h["data"].
print("health " + to_text(hd["status"])).

let v be client.version(base).
let vd as Map[Any, Any] be v["data"].
print("version " + to_text(vd["version"])).

let s be client.save_program(base, "hello", "print(\"hello from the api\").").
let sd as Map[Any, Any] be s["data"].
print("saved " + to_text(sd["id"])).

let l be client.list_programs(base).
let ll as List[Any] be l["data"].
print("listed " + to_text(len(ll))).

let g be client.get_program(base, to_int(to_text(sd["id"]))).
let gd as Map[Any, Any] be g["data"].
print("got " + to_text(gd["name"])).

let c1 be client.check_source(base, "print(42).").
let c1d as Map[Any, Any] be c1["data"].
print("check good " + to_text(c1d["ok"])).

let c2 be client.check_source(base, "let x be = 2.").
let c2d as Map[Any, Any] be c2["data"].
print("check bad " + to_text(c2d["ok"])).

let r1 be client.run_program(base, to_int(to_text(sd["id"]))).
let r1d as Map[Any, Any] be r1["data"].
print("run exit " + to_text(r1d["exit_code"])).
print("run out " + Strings.trim(to_text(r1d["stdout"]))).

let u be client.update_program(base, to_int(to_text(sd["id"])), {"source": "print(\"hello again\")."}).
print("updated " + to_text(u["status"])).

let r2 be client.run_program(base, to_int(to_text(sd["id"]))).
let r2d as Map[Any, Any] be r2["data"].
print("rerun out " + Strings.trim(to_text(r2d["stdout"]))).

let hist be client.run_history(base, to_int(to_text(sd["id"]))).
let hl as List[Any] be hist["data"].
print("runs " + to_text(len(hl))).

let d be client.delete_program(base, to_int(to_text(sd["id"]))).
print("deleted " + to_text(d["status"])).

let after be client.get_program(base, to_int(to_text(sd["id"]))).
print("after " + to_text(after["status"])).
