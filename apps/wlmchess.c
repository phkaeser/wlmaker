/* ========================================================================= */
/**
 * @file wlmchess.c
 *
 * A tiny chess game dock-app, in the spirit of minichess: Play chess against
 * the computer, right in the dock. Suitable for slow games over days, since
 * the game is saved after every move and restored on startup.
 *
 * Left-click a piece, then its destination, to move. Pawns promote to a
 * queen. Right-click takes back the last move (pair). Middle-click starts a
 * new game.
 *
 * Implements the full rules of movement: Castling, en passant, promotion;
 * detects checkmate, stalemate, the 50-move rule and insufficient material.
 * The computer opponent uses a small alpha-beta search.
 *
 * @copyright
 * Copyright (c) 2026 Philipp Kaeser (kaeser@gubbe.ch)
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <cairo.h>
#include <errno.h>
#include <inttypes.h>
#include <libbase/libbase.h>
#include <linux/input-event-codes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "wlm_dockapp.h"

/* == Declarations ========================================================= */

/** Piece types. Positive for white, negative for black. */
enum { EMPTY = 0, PAWN, KNIGHT, BISHOP, ROOK, QUEEN, KING };

/** Castling rights. */
enum { CASTLE_WK = 1, CASTLE_WQ = 2, CASTLE_BK = 4, CASTLE_BQ = 8 };

/** Maximum number of moves in a game, in plies. */
#define MAX_GAME_PLIES 1024
/** Maximum number of moves in a position. */
#define MAX_MOVES 256
/** Score for checkmate. */
#define MATE_SCORE 100000

/** A move. */
typedef struct {
    /** Source square, 0..63 (a1 = 0, h8 = 63). */
    int8_t                    from;
    /** Destination square. */
    int8_t                    to;
    /** Promotion piece type, or EMPTY. */
    int8_t                    promo;
    /** Piece type captured, for ordering. Filled by the generator. */
    int8_t                    captured;
} move_t;

/** Information to unmake a move. */
typedef struct {
    /** The move. */
    move_t                    move;
    /** The piece captured (signed), or EMPTY. */
    int8_t                    captured;
    /** Castling rights before the move. */
    uint8_t                   castling;
    /** En-passant square before the move, or -1. */
    int8_t                    ep;
    /** Halfmove clock before the move. */
    int16_t                   halfmove;
} undo_t;

/** A position. */
typedef struct {
    /** The board, a1 = 0 ... h8 = 63. */
    int8_t                    sq[64];
    /** Side to move: 1 for white, -1 for black. */
    int                       side;
    /** Castling rights, a bitmask of CASTLE_xx. */
    uint8_t                   castling;
    /** En-passant target square, or -1. */
    int8_t                    ep;
    /** Halfmove clock, for the 50-move rule. */
    int16_t                   halfmove;
} position_t;

/** Game outcome. */
typedef enum {
    RESULT_NONE,
    RESULT_WHITE_WINS,
    RESULT_BLACK_WINS,
    RESULT_DRAW,
} result_t;

/** State of the chess app. */
typedef struct {
    /** Search depth, in plies. */
    uint32_t                  depth;
    /** Whether the human plays black. */
    bool                      play_black;
    /** Whether to save and restore the game. */
    bool                      save;
    /** The current position. */
    position_t                pos;
    /** History of moves played, for take-back and saving. */
    undo_t                    history[MAX_GAME_PLIES];
    /** Number of entries in `history`. */
    int                       num_history;
    /** Selected square, or -1. */
    int                       selected;
    /** Whether the computer is to move on the next tick. */
    bool                      computer_pending;
    /** Outcome of the game. */
    result_t                  result;
    /** Board's left edge, in pixels, as last drawn. For mapping clicks. */
    int                       board_x;
    /** Board's top edge, in pixels, as last drawn. */
    int                       board_y;
    /** Size of a square, in pixels, as last drawn. 0 if not drawn yet. */
    int                       square_size;
    /** Node counter of the current search. */
    uint64_t                  nodes;
} chess_state_t;

/** Piece values, indexed by type. */
static const int _values[7] = { 0, 100, 320, 330, 500, 900, 0 };

/**
 * Piece-square bonuses, from white's perspective, a1 = index 0. A small set
 * of heuristics: Centralize knights & bishops, advance pawns, keep the king
 * tucked away.
 */
static const int8_t _pst_pawn[64] = {
     0,  0,  0,  0,  0,  0,  0,  0,
     5, 10, 10,-20,-20, 10, 10,  5,
     5, -5,-10,  0,  0,-10, -5,  5,
     0,  0,  0, 20, 20,  0,  0,  0,
     5,  5, 10, 25, 25, 10,  5,  5,
    10, 10, 20, 30, 30, 20, 10, 10,
    50, 50, 50, 50, 50, 50, 50, 50,
     0,  0,  0,  0,  0,  0,  0,  0,
};
/** Knight bonuses. */
static const int8_t _pst_knight[64] = {
   -50,-40,-30,-30,-30,-30,-40,-50,
   -40,-20,  0,  5,  5,  0,-20,-40,
   -30,  5, 10, 15, 15, 10,  5,-30,
   -30,  0, 15, 20, 20, 15,  0,-30,
   -30,  5, 15, 20, 20, 15,  5,-30,
   -30,  0, 10, 15, 15, 10,  0,-30,
   -40,-20,  0,  0,  0,  0,-20,-40,
   -50,-40,-30,-30,-30,-30,-40,-50,
};
/** Bishop bonuses. */
static const int8_t _pst_bishop[64] = {
   -20,-10,-10,-10,-10,-10,-10,-20,
   -10,  5,  0,  0,  0,  0,  5,-10,
   -10, 10, 10, 10, 10, 10, 10,-10,
   -10,  0, 10, 10, 10, 10,  0,-10,
   -10,  5,  5, 10, 10,  5,  5,-10,
   -10,  0,  5, 10, 10,  5,  0,-10,
   -10,  0,  0,  0,  0,  0,  0,-10,
   -20,-10,-10,-10,-10,-10,-10,-20,
};
/** Rook bonuses. */
static const int8_t _pst_rook[64] = {
     0,  0,  0,  5,  5,  0,  0,  0,
    -5,  0,  0,  0,  0,  0,  0, -5,
    -5,  0,  0,  0,  0,  0,  0, -5,
    -5,  0,  0,  0,  0,  0,  0, -5,
    -5,  0,  0,  0,  0,  0,  0, -5,
    -5,  0,  0,  0,  0,  0,  0, -5,
     5, 10, 10, 10, 10, 10, 10,  5,
     0,  0,  0,  0,  0,  0,  0,  0,
};
/** King bonuses (middle game). */
static const int8_t _pst_king[64] = {
    20, 30, 10,  0,  0, 10, 30, 20,
    20, 20,  0,  0,  0,  0, 20, 20,
   -10,-20,-20,-20,-20,-20,-20,-10,
   -20,-30,-30,-40,-40,-30,-30,-20,
   -30,-40,-40,-50,-50,-40,-40,-30,
   -30,-40,-40,-50,-50,-40,-40,-30,
   -30,-40,-40,-50,-50,-40,-40,-30,
   -30,-40,-40,-50,-50,-40,-40,-30,
};
/** Piece-square tables, indexed by type. */
static const int8_t *_pst[7] = {
    NULL, _pst_pawn, _pst_knight, _pst_bishop, _pst_rook, NULL, _pst_king };

/** Knight move deltas, as (file, rank). */
static const int _knight_d[8][2] = {
    { 1, 2 }, { 2, 1 }, { 2, -1 }, { 1, -2 },
    { -1, -2 }, { -2, -1 }, { -2, 1 }, { -1, 2 } };
/** King / queen directions, as (file, rank). First 4 are orthogonal. */
static const int _dirs[8][2] = {
    { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 },
    { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 } };

/** Light square color. */
static const uint32_t _color_light = 0xffcdb68f;
/** Dark square color. */
static const uint32_t _color_dark = 0xff8a6442;

/** Application state. */
static chess_state_t _state;

/** Commandline arguments. */
static const bs_arg_t _args[] = {
    BS_ARG_UINT32("depth", "Search depth of the computer opponent, in plies. "
                  "Higher is stronger, but slower.", 4, 1, 6, &_state.depth),
    BS_ARG_BOOL("black", "Play black. The computer opens.",
                false, &_state.play_black),
    BS_ARG_BOOL("save", "Save the game after each move, and restore it on "
                "startup.", true, &_state.save),
    BS_ARG_SENTINEL(),
};

/* == Rules ================================================================ */

/* ------------------------------------------------------------------------- */
/** @return Square index for (file, rank), or -1 if off-board. */
static inline int _sq(int file, int rank)
{
    if (file < 0 || file > 7 || rank < 0 || rank > 7) return -1;
    return rank * 8 + file;
}

/* ------------------------------------------------------------------------- */
/** Sets up the initial position. */
static void _position_init(position_t *p)
{
    static const int8_t back[8] = {
        ROOK, KNIGHT, BISHOP, QUEEN, KING, BISHOP, KNIGHT, ROOK };
    memset(p, 0, sizeof(*p));
    for (int f = 0; f < 8; ++f) {
        p->sq[_sq(f, 0)] = back[f];
        p->sq[_sq(f, 1)] = PAWN;
        p->sq[_sq(f, 6)] = -PAWN;
        p->sq[_sq(f, 7)] = -back[f];
    }
    p->side = 1;
    p->castling = CASTLE_WK | CASTLE_WQ | CASTLE_BK | CASTLE_BQ;
    p->ep = -1;
}

/* ------------------------------------------------------------------------- */
/** @return Whether square `s` is attacked by side `by` (1 or -1). */
static bool _attacked(const position_t *p, int s, int by)
{
    int f = s % 8, r = s / 8;

    // Pawns attack diagonally forward, so look diagonally backward.
    for (int df = -1; df <= 1; df += 2) {
        int t = _sq(f + df, r - by);
        if (0 <= t && p->sq[t] == by * PAWN) return true;
    }
    for (int i = 0; i < 8; ++i) {
        int t = _sq(f + _knight_d[i][0], r + _knight_d[i][1]);
        if (0 <= t && p->sq[t] == by * KNIGHT) return true;
        t = _sq(f + _dirs[i][0], r + _dirs[i][1]);
        if (0 <= t && p->sq[t] == by * KING) return true;
    }
    for (int i = 0; i < 8; ++i) {
        int slider = i < 4 ? ROOK : BISHOP;
        for (int k = 1; k < 8; ++k) {
            int t = _sq(f + k * _dirs[i][0], r + k * _dirs[i][1]);
            if (0 > t) break;
            int8_t pc = p->sq[t];
            if (EMPTY == pc) continue;
            if (pc == by * slider || pc == by * QUEEN) return true;
            break;
        }
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/** @return Square of `side`'s king, or -1. */
static int _king_square(const position_t *p, int side)
{
    for (int s = 0; s < 64; ++s) if (p->sq[s] == side * KING) return s;
    return -1;
}

/* ------------------------------------------------------------------------- */
/** @return Whether `side` is in check. */
static bool _in_check(const position_t *p, int side)
{
    int k = _king_square(p, side);
    return 0 <= k && _attacked(p, k, -side);
}

/* ------------------------------------------------------------------------- */
/** Appends a move to the list. */
static inline void _add(move_t *moves, int *n, const position_t *p,
                        int from, int to, int promo)
{
    int8_t c = p->sq[to];
    moves[*n].from = from;
    moves[*n].to = to;
    moves[*n].promo = promo;
    moves[*n].captured = c < 0 ? -c : c;
    (*n)++;
}

/* ------------------------------------------------------------------------- */
/**
 * Generates pseudo-legal moves for the side to move.
 *
 * @param p
 * @param moves
 * @param captures_only       Only generate captures and promotions.
 *
 * @return Number of moves.
 */
static int _generate(const position_t *p, move_t *moves, bool captures_only)
{
    int n = 0, side = p->side;
    for (int s = 0; s < 64; ++s) {
        int8_t pc = p->sq[s];
        if (EMPTY == pc || (pc > 0) != (side > 0)) continue;
        int type = pc > 0 ? pc : -pc;
        int f = s % 8, r = s / 8;

        switch (type) {
        case PAWN: {
            int last = side > 0 ? 7 : 0, start = side > 0 ? 1 : 6;
            int t = _sq(f, r + side);
            if (0 <= t && EMPTY == p->sq[t]) {
                if (t / 8 == last) {
                    _add(moves, &n, p, s, t, QUEEN);
                    if (!captures_only) _add(moves, &n, p, s, t, KNIGHT);
                } else if (!captures_only) {
                    _add(moves, &n, p, s, t, EMPTY);
                    int t2 = _sq(f, r + 2 * side);
                    if (r == start && EMPTY == p->sq[t2]) {
                        _add(moves, &n, p, s, t2, EMPTY);
                    }
                }
            }
            for (int df = -1; df <= 1; df += 2) {
                t = _sq(f + df, r + side);
                if (0 > t) continue;
                int8_t c = p->sq[t];
                if ((EMPTY != c && (c > 0) != (side > 0)) || t == p->ep) {
                    if (t / 8 == last) {
                        _add(moves, &n, p, s, t, QUEEN);
                        _add(moves, &n, p, s, t, KNIGHT);
                    } else {
                        _add(moves, &n, p, s, t, EMPTY);
                        if (t == p->ep) moves[n - 1].captured = PAWN;
                    }
                }
            }
            break;
        }
        case KNIGHT:
        case KING:
            for (int i = 0; i < 8; ++i) {
                int t = KNIGHT == type ?
                    _sq(f + _knight_d[i][0], r + _knight_d[i][1]) :
                    _sq(f + _dirs[i][0], r + _dirs[i][1]);
                if (0 > t) continue;
                int8_t c = p->sq[t];
                if (EMPTY == c ? !captures_only : (c > 0) != (side > 0)) {
                    _add(moves, &n, p, s, t, EMPTY);
                }
            }
            break;
        default: {
            int i0 = BISHOP == type ? 4 : 0, i1 = ROOK == type ? 4 : 8;
            for (int i = i0; i < i1; ++i) {
                for (int k = 1; k < 8; ++k) {
                    int t = _sq(f + k * _dirs[i][0], r + k * _dirs[i][1]);
                    if (0 > t) break;
                    int8_t c = p->sq[t];
                    if (EMPTY == c) {
                        if (!captures_only) _add(moves, &n, p, s, t, EMPTY);
                        continue;
                    }
                    if ((c > 0) != (side > 0)) _add(moves, &n, p, s, t, EMPTY);
                    break;
                }
            }
            break;
        }
        }
    }

    // Castling: Rights, empty squares, and no passing through check.
    if (!captures_only) {
        int r = side > 0 ? 0 : 7;
        int k = _sq(4, r);
        uint8_t ks = side > 0 ? CASTLE_WK : CASTLE_BK;
        uint8_t qs = side > 0 ? CASTLE_WQ : CASTLE_BQ;
        if ((p->castling & (ks | qs)) && p->sq[k] == side * KING &&
            !_attacked(p, k, -side)) {
            if ((p->castling & ks) && p->sq[_sq(7, r)] == side * ROOK &&
                EMPTY == p->sq[_sq(5, r)] && EMPTY == p->sq[_sq(6, r)] &&
                !_attacked(p, _sq(5, r), -side)) {
                _add(moves, &n, p, k, _sq(6, r), EMPTY);
            }
            if ((p->castling & qs) && p->sq[_sq(0, r)] == side * ROOK &&
                EMPTY == p->sq[_sq(1, r)] && EMPTY == p->sq[_sq(2, r)] &&
                EMPTY == p->sq[_sq(3, r)] &&
                !_attacked(p, _sq(3, r), -side)) {
                _add(moves, &n, p, k, _sq(2, r), EMPTY);
            }
        }
    }
    return n;
}

/* ------------------------------------------------------------------------- */
/** Removes castling rights affected by a move touching square `s`. */
static uint8_t _castling_mask(int s)
{
    switch (s) {
    case 0: return ~CASTLE_WQ;
    case 4: return ~(CASTLE_WK | CASTLE_WQ);
    case 7: return ~CASTLE_WK;
    case 56: return ~CASTLE_BQ;
    case 60: return ~(CASTLE_BK | CASTLE_BQ);
    case 63: return ~CASTLE_BK;
    default: return 0xff;
    }
}

/* ------------------------------------------------------------------------- */
/** Makes move `m`. Fills `u` for @ref _unmake. */
static void _make(position_t *p, move_t m, undo_t *u)
{
    int8_t pc = p->sq[m.from];
    int type = pc > 0 ? pc : -pc;
    u->move = m;
    u->captured = p->sq[m.to];
    u->castling = p->castling;
    u->ep = p->ep;
    u->halfmove = p->halfmove;

    // En passant: The captured pawn sits behind the target square.
    if (PAWN == type && m.to == p->ep) {
        int cap = m.to - 8 * p->side;
        u->captured = p->sq[cap];
        p->sq[cap] = EMPTY;
    }
    // Castling: Move the rook, too.
    if (KING == type && 2 == abs(m.to - m.from)) {
        int r = m.from / 8;
        if (m.to > m.from) {
            p->sq[_sq(5, r)] = p->sq[_sq(7, r)];
            p->sq[_sq(7, r)] = EMPTY;
        } else {
            p->sq[_sq(3, r)] = p->sq[_sq(0, r)];
            p->sq[_sq(0, r)] = EMPTY;
        }
    }

    p->sq[m.to] = EMPTY != m.promo ? p->side * m.promo : pc;
    p->sq[m.from] = EMPTY;
    p->ep = (PAWN == type && 16 == abs(m.to - m.from)) ?
        (m.from + m.to) / 2 : -1;
    p->castling &= _castling_mask(m.from) & _castling_mask(m.to);
    p->halfmove = (PAWN == type || EMPTY != u->captured) ? 0 : p->halfmove + 1;
    p->side = -p->side;
}

/* ------------------------------------------------------------------------- */
/** Takes back the move described by `u`. */
static void _unmake(position_t *p, const undo_t *u)
{
    move_t m = u->move;
    p->side = -p->side;
    int8_t pc = p->sq[m.to];
    if (EMPTY != m.promo) pc = p->side * PAWN;
    int type = pc > 0 ? pc : -pc;

    p->sq[m.from] = pc;
    p->sq[m.to] = u->captured;
    if (PAWN == type && m.to == u->ep) {
        p->sq[m.to] = EMPTY;
        p->sq[m.to - 8 * p->side] = u->captured;
    }
    if (KING == type && 2 == abs(m.to - m.from)) {
        int r = m.from / 8;
        if (m.to > m.from) {
            p->sq[_sq(7, r)] = p->sq[_sq(5, r)];
            p->sq[_sq(5, r)] = EMPTY;
        } else {
            p->sq[_sq(0, r)] = p->sq[_sq(3, r)];
            p->sq[_sq(3, r)] = EMPTY;
        }
    }
    p->castling = u->castling;
    p->ep = u->ep;
    p->halfmove = u->halfmove;
}

/* ------------------------------------------------------------------------- */
/** Generates legal moves only. @return Number of moves. */
static int _generate_legal(position_t *p, move_t *moves)
{
    move_t pseudo[MAX_MOVES];
    int n = _generate(p, pseudo, false), legal = 0;
    for (int i = 0; i < n; ++i) {
        undo_t u;
        _make(p, pseudo[i], &u);
        if (!_in_check(p, -p->side)) moves[legal++] = pseudo[i];
        _unmake(p, &u);
    }
    return legal;
}

/* ------------------------------------------------------------------------- */
/** @return Whether neither side can possibly mate. */
static bool _insufficient_material(const position_t *p)
{
    int minors = 0;
    for (int s = 0; s < 64; ++s) {
        int t = p->sq[s] > 0 ? p->sq[s] : -p->sq[s];
        if (PAWN == t || ROOK == t || QUEEN == t) return false;
        if (KNIGHT == t || BISHOP == t) minors++;
    }
    return minors <= 1;
}

/* ------------------------------------------------------------------------- */
/** Determines the outcome for the side to move. */
static result_t _evaluate_result(position_t *p)
{
    move_t moves[MAX_MOVES];
    if (0 == _generate_legal(p, moves)) {
        if (!_in_check(p, p->side)) return RESULT_DRAW;
        return p->side > 0 ? RESULT_BLACK_WINS : RESULT_WHITE_WINS;
    }
    if (100 <= p->halfmove || _insufficient_material(p)) return RESULT_DRAW;
    return RESULT_NONE;
}

/* == Search =============================================================== */

/* ------------------------------------------------------------------------- */
/** Static evaluation, from the perspective of the side to move. */
static int _evaluate(const position_t *p)
{
    int score = 0;
    for (int s = 0; s < 64; ++s) {
        int8_t pc = p->sq[s];
        if (EMPTY == pc) continue;
        int type = pc > 0 ? pc : -pc;
        // Tables are from white's view: Mirror ranks for black.
        int idx = pc > 0 ? s : (7 - s / 8) * 8 + s % 8;
        int v = _values[type] + (NULL != _pst[type] ? _pst[type][idx] : 0);
        score += pc > 0 ? v : -v;
    }
    return score * p->side;
}

/* ------------------------------------------------------------------------- */
/** Orders moves: Promotions and captures (MVV-LVA) first. */
static void _order(const position_t *p, move_t *moves, int n)
{
    int keys[MAX_MOVES];
    for (int i = 0; i < n; ++i) {
        int attacker = p->sq[moves[i].from];
        if (attacker < 0) attacker = -attacker;
        keys[i] = (moves[i].captured ? 10 * _values[moves[i].captured] -
                   _values[attacker] + 10000 : 0) +
            (QUEEN == moves[i].promo ? 20000 : 0);
    }
    // Insertion sort: Lists are short.
    for (int i = 1; i < n; ++i) {
        move_t m = moves[i];
        int k = keys[i], j = i - 1;
        while (j >= 0 && keys[j] < k) {
            moves[j + 1] = moves[j];
            keys[j + 1] = keys[j];
            j--;
        }
        moves[j + 1] = m;
        keys[j + 1] = k;
    }
}

/* ------------------------------------------------------------------------- */
/** Quiescence search: Resolves captures, to avoid horizon blunders. */
static int _quiesce(chess_state_t *s, position_t *p, int alpha, int beta,
                    int qdepth)
{
    s->nodes++;
    int stand = _evaluate(p);
    if (stand >= beta) return beta;
    if (stand > alpha) alpha = stand;
    if (0 >= qdepth) return alpha;

    move_t moves[MAX_MOVES];
    int n = _generate(p, moves, true);
    _order(p, moves, n);
    for (int i = 0; i < n; ++i) {
        undo_t u;
        _make(p, moves[i], &u);
        if (_in_check(p, -p->side)) {
            _unmake(p, &u);
            continue;
        }
        int score = -_quiesce(s, p, -beta, -alpha, qdepth - 1);
        _unmake(p, &u);
        if (score >= beta) return beta;
        if (score > alpha) alpha = score;
    }
    return alpha;
}

/* ------------------------------------------------------------------------- */
/** Negamax alpha-beta search. */
static int _search(chess_state_t *s, position_t *p, int depth, int ply,
                   int alpha, int beta)
{
    if (0 >= depth) return _quiesce(s, p, alpha, beta, 6);
    s->nodes++;
    if (100 <= p->halfmove) return 0;

    move_t moves[MAX_MOVES];
    int n = _generate(p, moves, false);
    _order(p, moves, n);
    bool any_legal = false;
    for (int i = 0; i < n; ++i) {
        undo_t u;
        _make(p, moves[i], &u);
        if (_in_check(p, -p->side)) {
            _unmake(p, &u);
            continue;
        }
        any_legal = true;
        int score = -_search(s, p, depth - 1, ply + 1, -beta, -alpha);
        _unmake(p, &u);
        if (score >= beta) return beta;
        if (score > alpha) alpha = score;
    }
    if (!any_legal) {
        // Checkmate (prefer quicker mates), or stalemate.
        return _in_check(p, p->side) ? -MATE_SCORE + ply : 0;
    }
    return alpha;
}

/* ------------------------------------------------------------------------- */
/**
 * Finds the computer's move. Picks randomly between moves of (nearly)
 * equal score, for variety.
 *
 * @return false if there is no legal move.
 */
static bool _find_best_move(chess_state_t *s, move_t *best_ptr)
{
    position_t *p = &s->pos;
    move_t moves[MAX_MOVES];
    int n = _generate_legal(p, moves);
    if (0 == n) return false;
    _order(p, moves, n);

    int scores[MAX_MOVES], best = -MATE_SCORE - 1;
    s->nodes = 0;
    for (int i = 0; i < n; ++i) {
        undo_t u;
        _make(p, moves[i], &u);
        // Full window per root move, so that scores are comparable.
        scores[i] = -_search(s, p, s->depth - 1, 1,
                             -MATE_SCORE - 1, MATE_SCORE + 1);
        _unmake(p, &u);
        if (scores[i] > best) best = scores[i];
    }

    int candidates = 0;
    for (int i = 0; i < n; ++i) {
        // Within 10 centipawns, unless it is about mate.
        int margin = best > MATE_SCORE / 2 ? 0 : 10;
        if (scores[i] >= best - margin) moves[candidates++] = moves[i];
    }
    *best_ptr = moves[rand() % candidates];
    bs_log(BS_DEBUG, "Searched %" PRIu64 " nodes, score %d",
           s->nodes, best);
    return true;
}

/* == Game ================================================================= */

/* ------------------------------------------------------------------------- */
/** @return Path of the save file, or NULL. Caller must free(). */
static char *_save_path(bool create_dir)
{
    const char *state_home = getenv("XDG_STATE_HOME");
    const char *home = getenv("HOME");
    char dir[1024];
    if (NULL != state_home && '\0' != state_home[0]) {
        snprintf(dir, sizeof(dir), "%s/wlmaker", state_home);
    } else if (NULL != home) {
        snprintf(dir, sizeof(dir), "%s/.local/state/wlmaker", home);
    } else {
        return NULL;
    }
    if (create_dir) {
        // Create the parent chain, as XDG may not have it yet.
        for (char *c = dir + 1; *c; ++c) {
            if ('/' != *c) continue;
            *c = '\0';
            mkdir(dir, 0700);
            *c = '/';
        }
        if (0 != mkdir(dir, 0700) && EEXIST != errno) return NULL;
    }
    char *path = malloc(strlen(dir) + 32);
    if (NULL != path) sprintf(path, "%s/wlmchess.txt", dir);
    return path;
}

/* ------------------------------------------------------------------------- */
/** Saves the game as a list of moves in coordinate notation. */
static void _save(chess_state_t *s)
{
    if (!s->save) return;
    char *path = _save_path(true);
    if (NULL == path) return;
    FILE *fp = fopen(path, "w");
    if (NULL == fp) {
        bs_log(BS_WARNING | BS_ERRNO, "Failed fopen(%s)", path);
        free(path);
        return;
    }
    fprintf(fp, "%s\n", s->play_black ? "black" : "white");
    for (int i = 0; i < s->num_history; ++i) {
        move_t m = s->history[i].move;
        fprintf(fp, "%c%d%c%d%s\n",
                'a' + m.from % 8, 1 + m.from / 8,
                'a' + m.to % 8, 1 + m.to / 8,
                KNIGHT == m.promo ? "n" : (QUEEN == m.promo ? "q" : ""));
    }
    fclose(fp);
    free(path);
}

/* ------------------------------------------------------------------------- */
/** Plays move `m`, appending to the history. */
static void _play(chess_state_t *s, move_t m)
{
    if (MAX_GAME_PLIES <= s->num_history) {
        s->result = RESULT_DRAW;
        return;
    }
    _make(&s->pos, m, &s->history[s->num_history++]);
    s->result = _evaluate_result(&s->pos);
}

/* ------------------------------------------------------------------------- */
/** Restores a saved game, replaying and validating every move. */
static void _load(chess_state_t *s)
{
    if (!s->save) return;
    char *path = _save_path(false);
    if (NULL == path) return;
    FILE *fp = fopen(path, "r");
    free(path);
    if (NULL == fp) return;

    char line[32];
    if (NULL != fgets(line, sizeof(line), fp)) {
        s->play_black = (0 == strncmp(line, "black", 5));
    }
    while (NULL != fgets(line, sizeof(line), fp) &&
           RESULT_NONE == s->result) {
        if (strlen(line) < 4) break;
        int from = _sq(line[0] - 'a', line[1] - '1');
        int to = _sq(line[2] - 'a', line[3] - '1');
        int promo = 'n' == line[4] ? KNIGHT : ('q' == line[4] ? QUEEN : EMPTY);
        move_t moves[MAX_MOVES];
        int n = _generate_legal(&s->pos, moves);
        bool found = false;
        for (int i = 0; i < n && !found; ++i) {
            if (moves[i].from == from && moves[i].to == to &&
                moves[i].promo == promo) {
                _play(s, moves[i]);
                found = true;
            }
        }
        if (!found) {
            bs_log(BS_WARNING, "Invalid move in saved game: %s", line);
            break;
        }
    }
    fclose(fp);
}

/* ------------------------------------------------------------------------- */
/** @return The human's side: 1 for white, -1 for black. */
static int _human_side(const chess_state_t *s)
{
    return s->play_black ? -1 : 1;
}

/* ------------------------------------------------------------------------- */
/** Starts a new game. */
static void _new_game(chess_state_t *s)
{
    _position_init(&s->pos);
    s->num_history = 0;
    s->selected = -1;
    s->result = RESULT_NONE;
    s->computer_pending = (s->pos.side != _human_side(s));
}

/* ------------------------------------------------------------------------- */
/** Initializes: Restores a saved game, or starts a new one. */
static bool _init(void *state_ptr)
{
    chess_state_t *s = state_ptr;
    srand((unsigned)bs_usec());
    bool play_black = s->play_black;
    _new_game(s);
    _load(s);
    // An explicit --black on the commandline only affects new games.
    if (0 == s->num_history) s->play_black = play_black;
    s->computer_pending = (RESULT_NONE == s->result &&
                           s->pos.side != _human_side(s));
    return true;
}

/* ------------------------------------------------------------------------- */
/** Makes the computer's move, if pending. */
static bool _update(void *state_ptr)
{
    chess_state_t *s = state_ptr;
    if (!s->computer_pending) return false;
    s->computer_pending = false;
    if (RESULT_NONE != s->result) return false;

    move_t m;
    if (_find_best_move(s, &m)) _play(s, m);
    _save(s);
    return true;
}

/* == Drawing ============================================================== */

/* ------------------------------------------------------------------------- */
/** Maps a board square to its screen (file, rank) position, 0..7. */
static void _screen_pos(const chess_state_t *s, int sq, int *col, int *row)
{
    if (s->play_black) {
        *col = 7 - sq % 8;
        *row = sq / 8;
    } else {
        *col = sq % 8;
        *row = 7 - sq / 8;
    }
}

/** Width of a piece sprite, in sprite pixels. */
#define SPRITE_W 5
/** Height of a piece sprite, in sprite pixels. */
#define SPRITE_H 6

/**
 * Piece sprites, indexed by type: One row per string, '#' is set. White
 * pieces get a dark drop shadow (one pixel right & down), which keeps them
 * legible on light squares; the sprite plus shadow fits a 7x7 pixel square.
 */
static const char *_sprites[7][SPRITE_H] = {
    [PAWN]   = { ".....", ".###.", ".###.", "..#..", ".###.", "#####" },
    [KNIGHT] = { ".##..", ".####", "#####", "#..##", "..###", "#####" },
    [BISHOP] = { "..#..", ".###.", ".#.#.", ".###.", "..#..", "#####" },
    [ROOK]   = { "#.#.#", "#####", ".###.", ".###.", ".###.", "#####" },
    [QUEEN]  = { "#.#.#", "#.#.#", "#####", ".###.", ".###.", "#####" },
    [KING]   = { "..#..", ".###.", "..#..", "#####", ".###.", "#####" },
};

/* ------------------------------------------------------------------------- */
/** Adds rectangles for all set pixels of sprite `type`, at an offset. */
static void _sprite_path(cairo_t *cairo_ptr, int type, int ox, int oy, int k)
{
    for (int sy = 0; sy < SPRITE_H; ++sy) {
        for (int sx = 0; sx < SPRITE_W; ++sx) {
            if ('#' != _sprites[type][sy][sx]) continue;
            cairo_rectangle(cairo_ptr, ox + sx * k, oy + sy * k, k, k);
        }
    }
}

/* ------------------------------------------------------------------------- */
/**
 * Draws piece `pc` into the square at device pixel (x, y), of size `sq`.
 * Expects an identity transformation.
 */
static void _draw_piece(cairo_t *cairo_ptr, int8_t pc, int x, int y, int sq)
{
    int type = pc > 0 ? pc : -pc;
    // Sprite pixels are scaled by whole device pixels: The sprite plus its
    // shadow is (SPRITE_W + 1) x (SPRITE_H + 1), centered in the square.
    int k = sq / (SPRITE_W + 2);
    if (k < 1) k = 1;
    int ox = x + (sq - (SPRITE_W + 1) * k) / 2;
    int oy = y + (sq - (SPRITE_H + 1) * k) / 2;
    if (0 < pc) {
        cairo_set_source_argb8888(cairo_ptr, 0xff2a1e12);
        _sprite_path(cairo_ptr, type, ox + k, oy + k, k);
        cairo_fill(cairo_ptr);
        cairo_set_source_argb8888(cairo_ptr, 0xfffcfaf0);
    } else {
        cairo_set_source_argb8888(cairo_ptr, 0xff141414);
    }
    _sprite_path(cairo_ptr, type, ox, oy, k);
    cairo_fill(cairo_ptr);
}

/* ------------------------------------------------------------------------- */
/** Fills square `sq` (in screen position) with `color`. */
static void _fill_square(cairo_t *cairo_ptr, const chess_state_t *s,
                         int col, int row, uint32_t color)
{
    cairo_set_source_argb8888(cairo_ptr, color);
    cairo_rectangle(cairo_ptr,
                    s->board_x + col * s->square_size,
                    s->board_y + row * s->square_size,
                    s->square_size, s->square_size);
    cairo_fill(cairo_ptr);
}

/* ------------------------------------------------------------------------- */
/** Draws the board, in whole device pixels so it stays crisp at any size. */
static void _draw(void *state_ptr, cairo_t *cairo_ptr,
                  unsigned width, unsigned height)
{
    chess_state_t *s = state_ptr;
    unsigned size = width < height ? width : height;
    int sq = (int)(size / 8);
    if (sq < 1) return;
    s->square_size = sq;
    s->board_x = (int)(width - 8 * sq) / 2;
    s->board_y = (int)(height - 8 * sq) / 2;

    cairo_save(cairo_ptr);
    cairo_set_antialias(cairo_ptr, CAIRO_ANTIALIAS_NONE);

    const move_t *last_ptr = 0 < s->num_history ?
        &s->history[s->num_history - 1].move : NULL;
    int check_sq = _in_check(&s->pos, s->pos.side) ?
        _king_square(&s->pos, s->pos.side) : -1;

    for (int i = 0; i < 64; ++i) {
        int col, row;
        _screen_pos(s, i, &col, &row);
        bool light = (i % 8 + i / 8) % 2;
        _fill_square(cairo_ptr, s, col, row, light ? _color_light : _color_dark);
        if (NULL != last_ptr && (i == last_ptr->from || i == last_ptr->to)) {
            _fill_square(cairo_ptr, s, col, row,
                         light ? 0xffd8c060 : 0xffa08a30);
        }
        if (i == check_sq) _fill_square(cairo_ptr, s, col, row, 0xffe03030);
        if (i == s->selected) _fill_square(cairo_ptr, s, col, row, 0xff40b040);
        if (EMPTY != s->pos.sq[i]) {
            _draw_piece(cairo_ptr, s->pos.sq[i],
                        s->board_x + col * sq, s->board_y + row * sq, sq);
        }
    }

    // Mark legal destinations of the selected piece with a small dot.
    if (0 <= s->selected) {
        move_t moves[MAX_MOVES];
        int n = _generate_legal(&s->pos, moves);
        int dot = sq >= 12 ? 4 : 2;
        cairo_set_source_argb8888(cairo_ptr, 0xff20c020);
        for (int i = 0; i < n; ++i) {
            if (moves[i].from != s->selected) continue;
            int col, row;
            _screen_pos(s, moves[i].to, &col, &row);
            cairo_rectangle(cairo_ptr,
                            s->board_x + col * sq + (sq - dot) / 2,
                            s->board_y + row * sq + (sq - dot) / 2,
                            dot, dot);
        }
        cairo_fill(cairo_ptr);
    }

    if (RESULT_NONE != s->result) {
        const char *text_ptr = "DRAW";
        if (RESULT_DRAW != s->result) {
            bool human_won = (RESULT_WHITE_WINS == s->result) ==
                (1 == _human_side(s));
            text_ptr = human_won ? "WIN!" : "MATE";
        }
        int band = 3 * sq;
        cairo_set_source_rgba(cairo_ptr, 0, 0, 0, 0.75);
        cairo_rectangle(cairo_ptr, s->board_x, s->board_y + (8 * sq - band) / 2,
                        8 * sq, band);
        cairo_fill(cairo_ptr);
        cairo_restore(cairo_ptr);
        // The text scales relative to the 64x64 layout.
        cairo_save(cairo_ptr);
        wlm_dockapp_scale(cairo_ptr, width, height);
        wlm_dockapp_draw_text_centered(cairo_ptr, 32, 39, 14,
                                       0xffffd040, text_ptr);
    }
    cairo_restore(cairo_ptr);
}

/* == Input ================================================================ */

/* ------------------------------------------------------------------------- */
/** Takes back moves, until it is the human's turn again. */
static void _take_back(chess_state_t *s)
{
    if (0 == s->num_history) return;
    do {
        _unmake(&s->pos, &s->history[--s->num_history]);
    } while (0 < s->num_history && s->pos.side != _human_side(s));
    s->result = RESULT_NONE;
    s->selected = -1;
    s->computer_pending = (s->pos.side != _human_side(s));
    _save(s);
}

/* ------------------------------------------------------------------------- */
/** Handles clicks: Select & move, take back, or new game. */
static bool _button(void *state_ptr, double x, double y,
                    uint32_t button, bool pressed)
{
    chess_state_t *s = state_ptr;
    if (!pressed || 0 == s->square_size) return false;

    if (BTN_MIDDLE == button) {
        _new_game(s);
        _save(s);
        return true;
    }
    if (BTN_RIGHT == button) {
        _take_back(s);
        return true;
    }
    if (BTN_LEFT != button) return false;
    if (RESULT_NONE != s->result || s->computer_pending ||
        s->pos.side != _human_side(s)) return false;

    // Map to a square, using the geometry of the last drawn board.
    double bx = x - s->board_x, by = y - s->board_y;
    if (bx < 0 || by < 0) return false;
    int col = (int)(bx / s->square_size), row = (int)(by / s->square_size);
    if (col > 7 || row > 7) return false;
    int sq = s->play_black ? _sq(7 - col, row) : _sq(col, 7 - row);

    int8_t pc = s->pos.sq[sq];
    if (EMPTY != pc && (pc > 0) == (s->pos.side > 0)) {
        s->selected = (sq == s->selected) ? -1 : sq;
        return true;
    }
    if (0 > s->selected) return false;

    move_t moves[MAX_MOVES];
    int n = _generate_legal(&s->pos, moves);
    for (int i = 0; i < n; ++i) {
        if (moves[i].from != s->selected || moves[i].to != sq) continue;
        // Promotions: Always to a queen, the first generated.
        if (EMPTY != moves[i].promo && QUEEN != moves[i].promo) continue;
        _play(s, moves[i]);
        s->selected = -1;
        s->computer_pending = (RESULT_NONE == s->result);
        _save(s);
        return true;
    }
    s->selected = -1;
    return true;
}

/* == Main program ========================================================= */
/** Main program. */
int main(int argc, const char **argv)
{
    _state.selected = -1;
    const wlm_dockapp_config_t config = {
        .app_id_ptr = "wlmaker.wlmchess",
        .args_ptr = _args,
        .interval_usec = 250000,
        .init_fn = _init,
        .update_fn = _update,
        .draw_fn = _draw,
        .button_fn = _button,
        .state_ptr = &_state,
    };
    return wlm_dockapp_run(argc, argv, &config);
}

/* == End of wlmchess.c ==================================================== */
